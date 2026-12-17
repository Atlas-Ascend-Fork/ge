/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "execution_plan_collector.h"
#include "special_kernel_rules.h"

#include <algorithm>
#include <cstring>
#include <dlfcn.h>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/checker.h"
#include "common/ge_inner_attrs.h"
#include "common/om2/om2_kernel_binary_utils.h"
#include "core/builder/custom_kernel_category.h"
#include "core/builder/node_types.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/critical_section_config.h"
#include "exe_graph/runtime/context_extend.h"
#include "execution_order_collector.h"
#include "framework/common/debug/ge_log.h"
#include "framework/common/scope_guard.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/fast_node_utils.h"
#include "graph/op_kernel_bin.h"
#include "common_collector_utils.h"
#include "kernel_code_builder.h"
#include "register/kernel_registry.h"

#include "common/om2/dynamic_codegen/execute_graph_dependencies.h"
#include "core/executor/multi_thread_topological/execution_data/free_launch_relation.h"

namespace gert {
namespace om2 {
namespace {
struct KernelBinDataView {
  uint32_t magic;
  uint32_t version;
  const void *data;
  uint64_t length;
  uint64_t placeholder;
};

using CustomOutputsCreator = ge::graphStatus (*)(KernelContext *);

// 自定义 kernel 的注册元数据（来自节点 attr）。后续扩展：值类配置（如 traceprint 开关）
// 加字段即可；符号类能力需同时在 LoadedCustomKernel 增加解析后指针、在
// PublishCustomKernelToRegistry 转发（KernelFuncs 已预留槽位）。
// 注意：C++17 无 defaulted 比较，新增字段必须同步扩展 operator==，否则冲突检测静默漏检。
struct CustomKernelMeta {
  std::string kernel_name;
  std::string so_path;
  std::string run_func_symbol;
  std::string outputs_creator_symbol;
  std::string category;

  bool operator==(const CustomKernelMeta &other) const {
    return (kernel_name == other.kernel_name) && (so_path == other.so_path) &&
           (run_func_symbol == other.run_func_symbol) && (outputs_creator_symbol == other.outputs_creator_symbol) &&
           (category == other.category);
  }
};

struct LoadedCustomKernel {
  CustomKernelMeta meta;  // 声明快照：重复注册的冲突检测依据
  KernelRegistry::KernelFunc run_func;
  CustomOutputsCreator outputs_creator;
  std::string critical_section;  // 由声明的类别换算得到的并发声明值
};

std::mutex &CustomKernelMutex() {
  static std::mutex mutex;
  return mutex;
}

std::unordered_map<std::string, LoadedCustomKernel> &LoadedCustomKernels() {
  static std::unordered_map<std::string, LoadedCustomKernel> kernels;
  return kernels;
}

UINT32 CreateCustomKernelOutputs(const ge::FastNode *node, KernelContext *context) {
  if (context == nullptr) {
    return static_cast<UINT32>(ge::GRAPH_PARAM_INVALID);
  }
  const char *kernel_type = nullptr;
  const auto *run_context = context->GetContext();
  if (run_context != nullptr && run_context->kernel_extend_info != nullptr) {
    const auto *const extend_info = reinterpret_cast<const gert::KernelExtendInfo *>(run_context->kernel_extend_info);
    kernel_type = extend_info->GetKernelType();
  }
  if (kernel_type == nullptr && node != nullptr) {
    kernel_type = node->GetTypePtr();
  }
  if (kernel_type == nullptr) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "Custom OutputsCreator has no kernel type in context or node");
    return static_cast<UINT32>(ge::GRAPH_PARAM_INVALID);
  }
  CustomOutputsCreator outputs_creator = nullptr;
  {
    std::lock_guard<std::mutex> lock(CustomKernelMutex());
    const auto iter = LoadedCustomKernels().find(kernel_type);
    if (iter != LoadedCustomKernels().end()) {
      outputs_creator = iter->second.outputs_creator;
    }
  }
  if (outputs_creator == nullptr) {
    GELOGE(ge::GRAPH_FAILED, "Custom OutputsCreator is not loaded for kernel type %s", kernel_type);
    return static_cast<UINT32>(ge::GRAPH_FAILED);
  }
  return static_cast<UINT32>(outputs_creator(context));
}

// 类别到并发声明值的对应关系。
// tiling、infer_shape 和没有声明类别都对应 NORMAL 线程，并发声明值为空串，不写入这张表。
const std::unordered_map<std::string, std::string> kCustomKernelCategoryToCriticalSection = {
    {"launch", kKernelLaunch},
    {"memory", kKernelUseMemory},
};

// 把节点上声明的类别换算成注册表里的并发声明值。
// 类别按 SplitCustomKernelCategories 的规则切分。
// 不能识别的类别被忽略并打警告，其余类别仍然有效。
// 声明了多个类别时，取线程优先级最高的类别。
std::string ResolveCustomKernelCriticalSection(const std::string &kernel_name, const std::string &declared) {
  std::unordered_set<std::string> categories;
  for (const auto &item : SplitCustomKernelCategories(declared)) {
    if (std::find(kCustomKernelCategories.cbegin(), kCustomKernelCategories.cend(), item) ==
        kCustomKernelCategories.cend()) {
      GELOGW(
          "Custom kernel %s has unknown category %s, it is ignored. Valid categories are launch, memory, tiling "
          "and infer_shape.",
          kernel_name.c_str(), item.c_str());
      continue;
    }
    categories.insert(item);
  }
  const char *selected = "none";
  std::string critical_section;
  for (const auto *const category : kCustomKernelCategories) {
    if (categories.count(category) == 0U) {
      continue;
    }
    selected = category;
    const auto iter = kCustomKernelCategoryToCriticalSection.find(category);
    if (iter != kCustomKernelCategoryToCriticalSection.cend()) {
      critical_section = iter->second;
    }
    break;
  }
  GELOGI("Custom kernel %s declares [%s], selected category is %s.", kernel_name.c_str(), declared.c_str(), selected);
  return critical_section;
}

ge::graphStatus ResolveCustomKernelMeta(const ge::FastNode &node, bool &is_custom_kernel, CustomKernelMeta &meta) {
  if (!IsCustomKernelNode(&node)) {
    return ge::GRAPH_SUCCESS;
  }
  const auto *const op_desc = node.GetOpDescBarePtr();
  meta.kernel_name = node.GetTypePtr();
  const std::string *const so_path_attr = ge::AttrUtils::GetStr(op_desc, gert::attr::kCustomKernelSoPath);
  GE_ASSERT_TRUE((so_path_attr != nullptr) && !so_path_attr->empty(),
                 "Custom kernel %s is missing its shared library path", meta.kernel_name.c_str());
  meta.so_path = *so_path_attr;
  const std::string *const run_func_symbol_attr = ge::AttrUtils::GetStr(op_desc, gert::attr::kCustomRunFuncSymbol);
  GE_ASSERT_TRUE((run_func_symbol_attr != nullptr) && !run_func_symbol_attr->empty(),
                 "Custom kernel %s is missing its RunFunc symbol", meta.kernel_name.c_str());
  meta.run_func_symbol = *run_func_symbol_attr;
  const std::string *const outputs_creator_symbol_attr =
      ge::AttrUtils::GetStr(op_desc, gert::attr::kCustomOutputsCreatorSymbol);
  meta.outputs_creator_symbol = (outputs_creator_symbol_attr != nullptr) ? *outputs_creator_symbol_attr : std::string();
  const std::string *const category_attr = ge::AttrUtils::GetStr(op_desc, gert::attr::kCustomKernelCategory);
  meta.category = (category_attr != nullptr) ? *category_attr : std::string();
  is_custom_kernel = true;
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus LoadCustomKernel(const CustomKernelMeta &meta, LoadedCustomKernel &kernel) {
  // 动态库可能在 dlopen 时自行注册 kernel。符号解析成功后保留句柄，即使节点声明与注册表冲突，
  // 也要保证注册表中的函数指针有效。句柄按路径保存，重试时复用同一个句柄。
  static std::unordered_map<std::string, void *> library_handles;
  const auto library = library_handles.find(meta.so_path);
  const bool newly_opened = library == library_handles.end();
  void *const so_handle = newly_opened ? dlopen(meta.so_path.c_str(), RTLD_NOW | RTLD_LOCAL) : library->second;
  GE_ASSERT_NOTNULL(so_handle, "Failed to load custom kernel library %s: %s", meta.so_path.c_str(), dlerror());
  auto *const run_symbol = dlsym(so_handle, meta.run_func_symbol.c_str());
  if (run_symbol == nullptr) {
    GELOGE(ge::GRAPH_FAILED, "Failed to resolve custom RunFunc %s in %s: %s", meta.run_func_symbol.c_str(),
           meta.so_path.c_str(), dlerror());
    if (newly_opened) {
      (void)dlclose(so_handle);
    }
    return ge::GRAPH_FAILED;
  }
  CustomOutputsCreator outputs_creator = nullptr;
  if (!meta.outputs_creator_symbol.empty()) {
    auto *const outputs_symbol = dlsym(so_handle, meta.outputs_creator_symbol.c_str());
    if (outputs_symbol == nullptr) {
      GELOGE(ge::GRAPH_FAILED, "Failed to resolve custom OutputsCreator %s in %s: %s",
             meta.outputs_creator_symbol.c_str(), meta.so_path.c_str(), dlerror());
      if (newly_opened) {
        (void)dlclose(so_handle);
      }
      return ge::GRAPH_FAILED;
    }
    outputs_creator = reinterpret_cast<CustomOutputsCreator>(outputs_symbol);
  }
  if (newly_opened) {
    library_handles.emplace(meta.so_path, so_handle);
  }
  kernel = {meta, reinterpret_cast<KernelRegistry::KernelFunc>(run_symbol), outputs_creator,
            ResolveCustomKernelCriticalSection(meta.kernel_name, meta.category)};
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus PublishCustomKernelToRegistry(const std::string &kernel_name, const LoadedCustomKernel &loaded) {
  // FXRT 显式自定义 kernel 通过进程级注册表供 pbody 按名查找。注册表以 kernel 名为键，每个 kernel 名只有一个条目。
  // 注册表中已经有同名条目时，只有它与本次登记的是同一个实现，并且线程归属相同，才视为重复登记并直接复用。
  // 同名的其他实现一律报错，不覆盖已有的条目，避免改变内置 kernel 或者其他模型的行为。
  const auto *const existing = KernelRegistry::GetInstance().FindKernelInfo(kernel_name);
  if (existing == nullptr) {
    KernelRegistry::KernelFuncs funcs{};
    funcs.run_func = loaded.run_func;
    funcs.outputs_creator = loaded.outputs_creator == nullptr ? nullptr : CreateCustomKernelOutputs;
    KernelRegistry::GetInstance().RegisterKernel(kernel_name, {funcs, loaded.critical_section});
  } else if (existing->func.run_func != loaded.run_func) {
    GELOGE(ge::GRAPH_FAILED,
           "Failed to register custom kernel %s: a kernel with the same name and a different implementation is "
           "already registered",
           kernel_name.c_str());
    return ge::GRAPH_FAILED;
  } else if (existing->critical_section != loaded.critical_section) {
    // 同一个实现可能已经通过其他途径登记，例如动态库中的 REGISTER_KERNEL，那种登记不经过类别的冲突检查。
    // 已登记的并发声明值与这里声明的类别不一致时，类别不会生效，所以按冲突处理。
    GELOGE(ge::GRAPH_FAILED,
           "Conflicting critical section for kernel %s: the registered one is [%s], the declared category resolves "
           "to [%s]",
           kernel_name.c_str(), existing->critical_section.c_str(), loaded.critical_section.c_str());
    return ge::GRAPH_FAILED;
  }
  GE_ASSERT_NOTNULL(KernelRegistry::GetInstance().FindKernelFuncs(kernel_name),
                    "KernelRegistry does not accept custom kernel %s", kernel_name.c_str());
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus RegisterCustomKernel(const ge::FastNode &node, bool &is_custom_kernel) {
  bool is_custom = false;
  CustomKernelMeta meta;
  GE_ASSERT_GRAPH_SUCCESS(ResolveCustomKernelMeta(node, is_custom, meta));
  if (!is_custom) {
    return ge::GRAPH_SUCCESS;
  }
  std::lock_guard<std::mutex> lock(CustomKernelMutex());
  auto &loaded_kernels = LoadedCustomKernels();
  const auto existing = loaded_kernels.find(meta.kernel_name);
  if (existing == loaded_kernels.end()) {
    LoadedCustomKernel kernel{};
    GE_ASSERT_GRAPH_SUCCESS(LoadCustomKernel(meta, kernel));
    GE_ASSERT_GRAPH_SUCCESS(PublishCustomKernelToRegistry(meta.kernel_name, kernel));
    loaded_kernels.emplace(meta.kernel_name, std::move(kernel));
  } else {
    GE_ASSERT_TRUE(existing->second.meta == meta, "Conflicting custom registration metadata for kernel %s",
                   meta.kernel_name.c_str());
    GE_ASSERT_GRAPH_SUCCESS(PublishCustomKernelToRegistry(meta.kernel_name, existing->second));
  }
  is_custom_kernel = true;
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus MaterializeConstOutput(const ge::FastNode &producer, gert::Chain &output_chain) {
  const auto *const kernel_funcs = KernelRegistry::GetInstance().FindKernelFuncs(producer.GetTypePtr());
  GE_ASSERT_NOTNULL(kernel_funcs, "No kernel functions registered for OM2 Const producer %s", producer.GetNamePtr());
  GE_ASSERT_NOTNULL(kernel_funcs->outputs_creator, "No outputs creator registered for OM2 Const producer %s",
                    producer.GetNamePtr());

  KernelContext context{};
  auto *const run_context = context.GetContext();
  run_context->input_size = 0U;
  run_context->output_size = 1U;
  run_context->output_start = run_context->values;
  run_context->values[0] = reinterpret_cast<AsyncAnyValue *>(&output_chain);
  return kernel_funcs->outputs_creator(&producer, &context);
}

std::string GetBinaryResourceKey(const gert::Chain &chain, const Om2ValueType value_type) {
  if (value_type == Om2ValueType::kGeKernelBinPtr) {
    const auto *const binary = chain.GetValue<const ge::OpKernelBinPtr *>();
    if ((binary == nullptr) || (*binary == nullptr) || ((*binary)->GetBinDataSize() == 0U)) {
      return {};
    }
    return ::gert::om2::GetKernelBinaryKey((*binary)->GetBinData(), (*binary)->GetBinDataSize());
  }
  const auto *const bin_data = chain.GetValue<const KernelBinDataView *>();
  if (bin_data == nullptr || bin_data->length == 0U) {
    return {};
  }
  return ::gert::om2::GetKernelBinaryKey(&bin_data->placeholder, static_cast<size_t>(bin_data->length));
}

ge::graphStatus CollectDefaultKernel(const KernelCollectContext &context, KernelProgramInfo &kernel_info) {
  const auto *const kernel_funcs = KernelRegistry::GetInstance().FindKernelFuncs(context.node.GetTypePtr());
  const auto output_policy = kernel_funcs != nullptr && kernel_funcs->outputs_creator != nullptr
                                 ? OutputCreatePolicy::kOutputsCreator
                                 : OutputCreatePolicy::kGraphBound;
  GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, output_policy, false, kernel_info));

  std::vector<KernelInputPortInfo> input_ports;
  input_ports.reserve(context.input_chain_indices.size());
  for (size_t i = 0U; i < context.input_chain_indices.size(); ++i) {
    input_ports.push_back({"input_" + std::to_string(i), Om2ValueType::kBytePtr});
  }
  std::vector<KernelInputPortInfo> output_ports;
  output_ports.reserve(context.output_chain_indices.size());
  for (size_t i = 0U; i < context.output_chain_indices.size(); ++i) {
    output_ports.push_back({"output_" + std::to_string(i), Om2ValueType::kBytePtr});
  }
  GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(context, input_ports, kernel_info));
  return SetOutputPortInfos(context, output_ports, kernel_info);
}

ge::graphStatus MaterializeConstInput(const ge::FastNode &node, const ChainNormalizer &chain_normalizer,
                                      const std::vector<uint32_t> &input_chain_indices, const uint32_t input_index,
                                      gert::Chain &input_chain, bool *const optional_restored = nullptr) {
  GE_ASSERT_TRUE(input_index < node.GetDataInNum());
  const ge::FastEdge *producer_edge = nullptr;
  for (const auto *const edge : node.GetAllInDataEdgesRef()) {
    if ((edge != nullptr) && (edge->dst_input == static_cast<int32_t>(input_index))) {
      GE_ASSERT_TRUE(producer_edge == nullptr, "OM2 kernel %s input %u has multiple producers", node.GetNamePtr(),
                     input_index);
      producer_edge = edge;
    }
  }
  GE_ASSERT_NOTNULL(producer_edge, "OM2 kernel %s input %u has no producer", node.GetNamePtr(), input_index);
  const ge::FastNode *producer = producer_edge->src;
  GE_ASSERT_NOTNULL(producer);
  int32_t producer_output = producer_edge->src_output;
  if (!IsConstType(producer->GetTypePtr())) {
    producer = chain_normalizer.FindConstProducer(input_chain_indices[input_index]);
    producer_output = 0;
  }
  if (optional_restored != nullptr) {
    *optional_restored = (producer != nullptr);
    if (producer == nullptr) {
      return ge::GRAPH_SUCCESS;
    }
  }
  GE_ASSERT_NOTNULL(producer, "OM2 kernel %s input %u has no Const producer", node.GetNamePtr(), input_index);
  GE_ASSERT_TRUE(IsConstType(producer->GetTypePtr()), "OM2 kernel %s input %u must be driven by Const",
                 node.GetNamePtr(), input_index);
  GE_ASSERT_TRUE((producer_output == 0) && (producer->GetDataOutNum() == 1U),
                 "OM2 Const producer %s has invalid output index %d", producer->GetNamePtr(), producer_output);
  return MaterializeConstOutput(*producer, input_chain);
}

ge::graphStatus PrepareBuilderConstInputs(const ge::FastNode &node, const ChainNormalizer &chain_normalizer,
                                          const KernelCodeBuilder &builder,
                                          const std::vector<uint32_t> &input_chain_indices,
                                          std::vector<gert::Chain> &input_chains,
                                          std::vector<uint32_t> &ordinary_restore_indices) {
  ordinary_restore_indices = builder.GetRestoreConstInputIndices();
  auto restore_input_indices = ordinary_restore_indices;
  std::sort(restore_input_indices.begin(), restore_input_indices.end());
  for (const auto input_index : restore_input_indices) {
    GE_ASSERT_TRUE(input_index < node.GetDataInNum(), "OM2 kernel %s const input index %u is out of range",
                   node.GetNamePtr(), input_index);
    const bool optional = builder.IsConstInputOptional(input_index);
    bool restored = true;
    GE_ASSERT_GRAPH_SUCCESS(MaterializeConstInput(node, chain_normalizer, input_chain_indices, input_index,
                                                  input_chains[input_index], optional ? &restored : nullptr),
                            "Failed to materialize OM2 kernel %s const input %u", node.GetNamePtr(), input_index);
    if (!restored) {
      ordinary_restore_indices.erase(
          std::remove(ordinary_restore_indices.begin(), ordinary_restore_indices.end(), input_index),
          ordinary_restore_indices.end());
    }
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus CollectKernelSkeleton(const KernelCollectContext &context,
                                      const std::shared_ptr<KernelCodeBuilder> &builder,
                                      KernelProgramInfo &kernel_info) {
  if (builder != nullptr) {
    GE_ASSERT_GRAPH_SUCCESS(builder->Collect(context, kernel_info), "Failed to collect OM2 kernel %s type %s",
                            context.node.GetNamePtr(), context.node.GetTypePtr());
    GE_ASSERT_TRUE(!kernel_info.require_compute_node_info || kernel_info.compute_node_index != kInvalidProgramIndex,
                   "OM2 kernel %s type %s requires CNI: missing gert.source_op on external graphs or internal binding",
                   context.node.GetNamePtr(), context.node.GetTypePtr());
  } else {
    GE_ASSERT_GRAPH_SUCCESS(CollectDefaultKernel(context, kernel_info),
                            "Failed to collect default OM2 kernel %s type %s", context.node.GetNamePtr(),
                            context.node.GetTypePtr());
  }
  kernel_info.code_builder = builder;
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus CollectBinaryResourceKeys(const ge::FastNode &node, const ChainNormalizer &chain_normalizer,
                                          const std::vector<uint32_t> &input_chain_indices,
                                          std::vector<gert::Chain> &input_chains, KernelProgramInfo &kernel_info) {
  for (size_t input_index = 0U; input_index < kernel_info.inputs.size(); ++input_index) {
    const auto &port = kernel_info.inputs[input_index];
    const auto binding = ResolveConstResourceBinding(kernel_info, input_index);
    if ((binding != ChainBindingKind::kBinary) && (binding != ChainBindingKind::kGeKernelBinary)) {
      continue;
    }
    GE_ASSERT_TRUE(input_index < input_chain_indices.size() && input_chain_indices[input_index] == port.chain_index,
                   "OM2 kernel %s binary input has unknown chain %u", node.GetNamePtr(), port.chain_index);
    GE_ASSERT_GRAPH_SUCCESS(MaterializeConstInput(node, chain_normalizer, input_chain_indices,
                                                  static_cast<uint32_t>(input_index), input_chains[input_index]),
                            "Failed to materialize OM2 kernel binary input %zu", input_index);
    const auto binary_type = binding == ChainBindingKind::kGeKernelBinary ? Om2ValueType::kGeKernelBinPtr
                                                                          : Om2ValueType::kGertKernelBinDataPtr;
    const auto resource_key = GetBinaryResourceKey(input_chains[input_index], binary_type);
    GE_ASSERT_TRUE(!resource_key.empty(), "OM2 kernel %s binary input %zu has no binary payload", node.GetNamePtr(),
                   input_index);
    kernel_info.binary_resource_keys[port.chain_index] = resource_key;
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus CollectFeedBindings(const KernelCollectContext &context, const ChainNormalizer &chain_normalizer,
                                    const bool has_builder, KernelProgramInfo &kernel_info) {
  const auto &node = context.node;
  const auto &input_chain_indices = context.input_chain_indices;
  for (uint32_t port = 0U; port < input_chain_indices.size(); ++port) {
    if (!chain_normalizer.IsUnresolvedFeed(input_chain_indices[port])) {
      continue;
    }
    const auto *binding = FindSpecialFeedBinding(node.GetTypePtr(), port);
    if (binding == nullptr) {
      continue;
    }
    const auto existing =
        std::find_if(kernel_info.chain_updates.cbegin(), kernel_info.chain_updates.cend(), [port](const auto &update) {
          return update.source_kind == ChainSourceKind::kInputBindingRequest && update.input_port == port;
        });
    if (existing == kernel_info.chain_updates.cend()) {
      RequestInputBinding(context, port, binding->kind, binding->phase, kernel_info);
    } else {
      GE_ASSERT_TRUE(existing->binding_kind == binding->kind && existing->binding_phase == binding->phase,
                     "OM2 kernel %s input %u disagrees with its feed binding rule", node.GetNamePtr(), port);
    }
  }
  for (const auto &update : kernel_info.chain_updates) {
    if (update.source_kind != ChainSourceKind::kInputBindingRequest) {
      continue;
    }
    GE_ASSERT_TRUE(update.input_port >= 0 && static_cast<uint64_t>(update.input_port) < input_chain_indices.size() &&
                       input_chain_indices[update.input_port] == update.chain_index,
                   "Invalid binding port on OM2 kernel %s", node.GetNamePtr());
  }
  if (kernel_info.impl_type != KernelImplType::kEmptyImpl) {
    for (uint32_t port = 0U; port < kernel_info.inputs.size() && port < input_chain_indices.size(); ++port) {
      const auto &input = kernel_info.inputs[port];
      if (input.chain_index != input_chain_indices[port] || !chain_normalizer.IsUnresolvedFeed(input.chain_index)) {
        continue;
      }
      const auto has_request = std::any_of(
          kernel_info.chain_updates.cbegin(), kernel_info.chain_updates.cend(), [port](const ChainUpdate &update) {
            return update.source_kind == ChainSourceKind::kInputBindingRequest && update.input_port == port;
          });
      // Legacy extension builders use void* ports to forward another port's resource.
      // With no resource declaration elsewhere, ResolveExternalFeeds still treats the feed as model input.
      const bool extension_forwarding = has_builder && input.value_type == Om2ValueType::kVoidPtr;
      if (!has_request && !extension_forwarding) {
        RequestInputBinding(context, port, ChainBindingKind::kNone, ChainBindingPhase::kNone, kernel_info);
      }
    }
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus RecordCompileTimeFoldedConsts(const std::vector<uint32_t> &ordinary_restore_indices,
                                              const std::vector<uint32_t> &input_chain_indices,
                                              KernelProgramInfo &kernel_info) {
  if (kernel_info.impl_type != KernelImplType::kCodegenImpl) {
    return ge::GRAPH_SUCCESS;
  }
  kernel_info.compile_time_const_chain_indices.reserve(ordinary_restore_indices.size());
  for (const auto input_index : ordinary_restore_indices) {
    GE_ASSERT_TRUE(input_index < input_chain_indices.size());
    kernel_info.compile_time_const_chain_indices.push_back(input_chain_indices[input_index]);
  }
  return ge::GRAPH_SUCCESS;
}

bool IsExecutableKernel(const ge::FastNode &node) {
  const auto *const type = node.GetTypePtr();
  return !(IsFeedType(type) || IsConstFeedType(type) || IsOutputType(type) || IsTypeOutputData(type) ||
           IsInnerDataType(type) || IsInnerOutput(type) || IsIfOrCaseType(type) || IsWhileType(type) ||
           IsSubgraphCall(type) || IsConstType(type));
}

bool IsControlSkeletonNode(const char *const type) {
  return IsSwitchNotifyNode(type) || IsBranchPivot(type) || IsBranchDone(type) || IsWaitAnyone(type) ||
         IsWatcherPlaceholderNode(type) || IsCondSwitchNotifyNode(type) || (strcmp(type, "Enter") == 0) ||
         (strcmp(type, "Exit") == 0);
}

bool IsConditionalNode(const char *const type) {
  return IsIfOrCaseType(type);
}

void CollectRestoredLaunchFreeEdges(const ge::ExecuteGraph &graph,
                                    const std::unordered_map<const ge::FastNode *, uint32_t> &indices,
                                    ProgramBlock &program) {
  const auto edges = graph.GetExtAttr<FreeLaunchRelations>(kOm2RestoredLaunchFreeEdges);
  if (edges == nullptr) {
    return;
  }
  for (const auto &edge : *edges) {
    const auto launch = indices.find(edge.second);
    const auto free = indices.find(edge.first);
    if (launch != indices.end() && free != indices.end()) {
      program.restored_launch_free_edges.push_back({launch->second, free->second});
    }
  }
}

void CollectChainDependencies(ProgramBlock &program_block) {
  std::unordered_map<uint32_t, std::vector<uint32_t>> producers_by_chain;
  std::set<std::pair<uint32_t, uint32_t>> dependencies;
  for (uint32_t kernel_index = 0U; kernel_index < program_block.kernels.size(); ++kernel_index) {
    if (program_block.kernels[kernel_index].impl_type == KernelImplType::kEmptyImpl) {
      // EmptyImpl kernels (e.g. GetSessionId) publish Load-bound values; consumers do not
      // depend on their execution order. Keeping their edges would force the multithread
      // plan to fail back to serial because they never appear in any root step.
      continue;
    }
    for (const auto &output : program_block.kernels[kernel_index].outputs) {
      producers_by_chain[output.chain_index].push_back(kernel_index);
    }
  }
  for (uint32_t kernel_index = 0U; kernel_index < program_block.kernels.size(); ++kernel_index) {
    if (program_block.kernels[kernel_index].impl_type == KernelImplType::kEmptyImpl) {
      continue;
    }
    for (const auto &input : program_block.kernels[kernel_index].inputs) {
      const auto producer = producers_by_chain.find(input.chain_index);
      if (producer == producers_by_chain.cend()) {
        continue;
      }
      for (const uint32_t predecessor : producer->second) {
        if (predecessor != kernel_index) {
          dependencies.emplace(predecessor, kernel_index);
        }
      }
    }
  }
  for (const auto &dependency : dependencies) {
    program_block.kernel_dependencies.push_back({dependency.first, dependency.second});
  }
}

// RT2 does not schedule graph plumbing nodes as additional control
// dependencies.  They are represented by the executable nodes on either side
// of the boundary (or by the structured region itself).
bool IsAdditionalDependencyNode(const ge::FastNode &node) {
  const auto *const type = node.GetTypePtr();
  return !(IsFeedType(type) || IsConstFeedType(type) || IsOutputType(type) || IsTypeOutputData(type) ||
           IsInnerDataType(type) || IsInnerOutput(type) || IsConstType(type));
}

ExecutionOrderPolicy GetExecutionOrderPolicy(const ProgramPlanType plan_type) {
  return plan_type == ProgramPlanType::kStructuredTopological ? ExecutionOrderPolicy::kFifo
                                                              : ExecutionOrderPolicy::kPriority;
}

ge::graphStatus GetBranchIndex(const ge::FastNode &node, const size_t branch_count, uint32_t &branch_index) {
  int64_t value = -1;
  GE_ASSERT_TRUE(ge::AttrUtils::GetInt(node.GetOpDescBarePtr(), ge::kRelativeBranch, value),
                 "OM2 canonical If control node %s has no branch attribute", node.GetNamePtr());
  GE_ASSERT_TRUE((value > 0) && (static_cast<size_t>(value) <= branch_count),
                 "OM2 canonical If control node %s has invalid branch %ld for %zu branches", node.GetNamePtr(), value,
                 branch_count);
  branch_index = static_cast<uint32_t>(value);
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus GetSwitchOutputIndex(const ge::FastNode &pivot, const ge::FastNode &switch_notify,
                                     uint32_t &output_index) {
  const ge::FastEdge *matched = nullptr;
  for (const auto *const edge : pivot.GetAllInDataEdgesRef()) {
    if ((edge == nullptr) || (edge->dst_input != 0)) {
      continue;
    }
    GE_ASSERT_TRUE(matched == nullptr, "OM2 branch pivot %s has multiple input-0 edges", pivot.GetNamePtr());
    matched = edge;
  }
  GE_ASSERT_NOTNULL(matched, "OM2 branch pivot %s has no input-0 edge", pivot.GetNamePtr());
  GE_ASSERT_TRUE((matched->src == &switch_notify) && (matched->src_output > 0),
                 "OM2 branch pivot %s is not driven by a SwitchNotify branch output", pivot.GetNamePtr());
  output_index = static_cast<uint32_t>(matched->src_output);
  return ge::GRAPH_SUCCESS;
}

template <typename Predicate>
ge::FastNode *FindUniqueNode(ge::ExecuteGraph &graph, Predicate predicate) {
  ge::FastNode *matched = nullptr;
  for (auto *const node : graph.GetDirectNode()) {
    if ((node != nullptr) && predicate(*node)) {
      GE_ASSERT_TRUE(matched == nullptr, "OM2 canonical control graph %s contains duplicate control nodes",
                     graph.GetName().c_str());
      matched = node;
    }
  }
  return matched;
}

bool IsZeroIndegreeBranchNode(const ge::FastNode &node) {
  return IsInnerDataType(node.GetTypePtr()) || IsConstType(node.GetTypePtr());
}

bool IsGuardedByPivot(const ge::FastNode &node) {
  if (IsZeroIndegreeBranchNode(node)) {
    return false;
  }
  const auto has_nonzero_source = [](const ge::FastEdge *const edge) {
    return (edge != nullptr) && !IsZeroIndegreeBranchNode(*edge->src);
  };
  for (const auto *const edge : node.GetAllInDataEdgesRef()) {
    if (has_nonzero_source(edge)) {
      return false;
    }
  }
  for (const auto *const edge : node.GetAllInControlEdgesRef()) {
    if (has_nonzero_source(edge)) {
      return false;
    }
  }
  return true;
}

bool HasInnerDataControlEdges(const ge::ExecuteGraph &graph) {
  for (const auto *const node : graph.GetDirectNode()) {
    const auto *const type = node->GetTypePtr();
    if ((!IsExecutableKernel(*node) && !IsConditionalNode(type)) || IsControlSkeletonNode(type)) {
      continue;
    }
    for (const auto *const edge : node->GetAllInControlEdgesRef()) {
      if (edge != nullptr && edge->src != nullptr && IsInnerDataType(edge->src->GetTypePtr())) {
        return true;
      }
    }
  }
  return false;
}

bool HasControlEdge(const ge::FastNode &src, const ge::FastNode &dst) {
  for (const auto *const edge : dst.GetAllInControlEdgesRef()) {
    if ((edge != nullptr) && (edge->src == &src)) {
      return true;
    }
  }
  return false;
}

void AddVirtualDependency(std::vector<VirtualDependency> &dependencies, const ge::FastNode *const src,
                          const ge::FastNode *const dst) {
  if ((src == nullptr) || (dst == nullptr) || (src == dst)) {
    return;
  }
  // Keep every effective RT2 AddAdditionalInfo event.  The insertion order is
  // observable because virtual edges are consumed by the FIFO ready queue.
  dependencies.push_back({src, dst});
}

}  // namespace

struct ExecutionPlanCollector::CanonicalIfAnalysis {
  ge::ExecuteGraph *condition_graph = nullptr;
  ge::FastNode *switch_notify = nullptr;
  ge::FastNode *wait_anyone = nullptr;
  std::vector<uint32_t> selector_to_subgraph;
  std::vector<std::string> branch_entry_node_names;
  std::vector<std::string> branch_exit_node_names;
  std::vector<std::vector<std::string>> guarded_entry_node_names;
  std::vector<std::vector<std::string>> completion_node_names;
  std::string join_node_name;
  std::vector<std::string> parent_predecessor_node_names;
  std::vector<std::string> parent_continuation_node_names;
};

ge::graphStatus ExecutionPlanCollector::Collect(ge::ExecuteGraph &execute_graph,
                                                const ChainNormalizer &chain_normalizer, ProgramPlanType plan_type,
                                                ProgramBlock &program_block) const {
  program_block = {};
  program_block.plan_type = plan_type;
  program_block.root_region_index = 0U;
  program_block.regions.push_back({0U, execute_graph.GetName(), {}});
  switch (plan_type) {
    case ProgramPlanType::kSequential:
      return CollectSequential(execute_graph, chain_normalizer, program_block);
    case ProgramPlanType::kStructuredTopological:
    case ProgramPlanType::kStructuredTopologicalPriority: {
      const auto ret = CollectRegion(execute_graph, chain_normalizer, 0U, program_block);
      if (ret == ge::GRAPH_SUCCESS) {
        CollectChainDependencies(program_block);
      }
      return ret;
    }
    default:
      break;
  }
  GELOGE(ge::GRAPH_FAILED, "Unknown OM2 plan type for graph %s", execute_graph.GetName().c_str());
  return ge::GRAPH_FAILED;
}

ge::graphStatus ExecutionPlanCollector::CollectSequential(ge::ExecuteGraph &execute_graph,
                                                          const ChainNormalizer &chain_normalizer,
                                                          ProgramBlock &program_block) const {
  std::vector<const ge::FastNode *> ordered_nodes;
  std::unordered_map<const ge::FastNode *, uint32_t> nodes_to_kernel_indices;
  std::unordered_map<uint32_t, uint32_t> output_chains_to_kernel_indices;
  std::set<std::pair<uint32_t, uint32_t>> dependencies;
  const std::vector<VirtualDependency> virtual_dependencies;
  // kSequential comes from RT2 kSequentialPriority, whose online builder orders nodes by
  // ReadInNodesByPriority. Align with it so critical-path kernels run first in both modes;
  // nodes without a "priority" attr keep the default (max) and stay in FIFO relative order.
  GE_ASSERT_GRAPH_SUCCESS(ExecutionOrderCollector().Collect(execute_graph, virtual_dependencies,
                                                            ExecutionOrderPolicy::kPriorityAllNodes, ordered_nodes));
  for (const auto *const node : ordered_nodes) {
    const auto *const type = node->GetTypePtr();
    if (IsIfOrCaseType(type) || IsWhileType(type) || IsSubgraphCall(type) || IsControlSkeletonNode(type)) {
      GELOGE(ge::GRAPH_FAILED, "OM2 sequential graph %s contains control node %s type %s",
             execute_graph.GetName().c_str(), node->GetNamePtr(), type);
      return ge::GRAPH_FAILED;
    }
    if (IsExecutableKernel(*node)) {
      uint32_t kernel_index = kInvalidProgramIndex;
      GE_ASSERT_GRAPH_SUCCESS(AppendKernel(*node, chain_normalizer, 0U, program_block, &kernel_index));
      if (kernel_index != kInvalidProgramIndex) {
        nodes_to_kernel_indices[node] = kernel_index;
        const bool is_empty_impl = program_block.kernels[kernel_index].impl_type == KernelImplType::kEmptyImpl;
        if (!is_empty_impl) {
          for (const auto &input : program_block.kernels[kernel_index].inputs) {
            const auto producer = output_chains_to_kernel_indices.find(input.chain_index);
            if ((producer != output_chains_to_kernel_indices.cend()) && (producer->second != kernel_index)) {
              dependencies.emplace(producer->second, kernel_index);
            }
          }
          for (const auto *const edge : node->GetAllInControlEdgesRef()) {
            if (edge == nullptr) {
              continue;
            }
            const auto producer = nodes_to_kernel_indices.find(edge->src);
            if ((producer != nodes_to_kernel_indices.cend()) && (producer->second != kernel_index)) {
              dependencies.emplace(producer->second, kernel_index);
            }
          }
          for (const auto &output : program_block.kernels[kernel_index].outputs) {
            output_chains_to_kernel_indices[output.chain_index] = kernel_index;
          }
        }
      }
    }
  }
  for (const auto &dependency : dependencies) {
    program_block.kernel_dependencies.push_back({dependency.first, dependency.second});
  }
  CollectRestoredLaunchFreeEdges(execute_graph, nodes_to_kernel_indices, program_block);
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ExecutionPlanCollector::CollectKernel(const ge::FastNode &node, const ChainNormalizer &chain_normalizer,
                                                      ProgramBlock &program_block, uint32_t &kernel_index) const {
  bool is_custom_kernel = false;
  GE_ASSERT_GRAPH_SUCCESS(RegisterCustomKernel(node, is_custom_kernel));
  auto builder = KernelCodeBuilderFactory::GetInstance().Create(node.GetTypePtr());

  std::vector<uint32_t> input_chain_indices;
  std::vector<uint32_t> output_chain_indices;
  GE_ASSERT_GRAPH_SUCCESS(chain_normalizer.GetInputChainIndices(node, input_chain_indices));
  GE_ASSERT_GRAPH_SUCCESS(chain_normalizer.GetOutputChainIndices(node, output_chain_indices));

  std::vector<gert::Chain> input_chains(node.GetDataInNum());
  std::vector<gert::Chain> output_chains(node.GetDataOutNum());
  const ge::ScopeGuard chain_guard([&input_chains, &output_chains]() {
    for (auto &chain : input_chains) {
      chain.Set(nullptr, nullptr);
    }
    for (auto &chain : output_chains) {
      chain.Set(nullptr, nullptr);
    }
  });

  // 1. Only special/extension builders pre-materialize Const inputs read at collect time.
  std::vector<uint32_t> ordinary_restore_indices;
  if (builder != nullptr) {
    GE_ASSERT_GRAPH_SUCCESS(PrepareBuilderConstInputs(node, chain_normalizer, *builder, input_chain_indices,
                                                      input_chains, ordinary_restore_indices));
  }

  // 2. Collect KernelProgramInfo skeleton via special handler or default KernelRegistry path.
  KernelProgramInfo kernel_info;
  const KernelCollectContext context{node,         input_chain_indices, output_chain_indices,
                                     input_chains, output_chains,       ordinary_restore_indices};
  GE_ASSERT_GRAPH_SUCCESS(CollectKernelSkeleton(context, builder, kernel_info));
  kernel_info.is_custom_kernel = is_custom_kernel;

  // 3. Classify special Const ports and extract binary resource keys.
  ClassifyBuiltinConstInputs(node, chain_normalizer, input_chain_indices, kernel_info);
  GE_ASSERT_GRAPH_SUCCESS(
      CollectBinaryResourceKeys(node, chain_normalizer, input_chain_indices, input_chains, kernel_info));

  // 4. Finalize implementation kind, external Feed bindings, and compile-time folded Consts.
  kernel_info.impl_type = builder == nullptr ? KernelImplType::kRunFuncImpl : builder->GetImplType();
  GE_ASSERT_GRAPH_SUCCESS(CollectFeedBindings(context, chain_normalizer, builder != nullptr, kernel_info));
  GE_ASSERT_GRAPH_SUCCESS(RecordCompileTimeFoldedConsts(ordinary_restore_indices, input_chain_indices, kernel_info));

  kernel_index = static_cast<uint32_t>(program_block.kernels.size());
  program_block.kernels.emplace_back(std::move(kernel_info));
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ExecutionPlanCollector::CollectRegion(ge::ExecuteGraph &execute_graph,
                                                      const ChainNormalizer &chain_normalizer, uint32_t region_index,
                                                      ProgramBlock &program_block) const {
  std::unordered_map<const ge::FastNode *, CanonicalIfAnalysis> if_analyses;
  std::vector<VirtualDependency> virtual_dependencies;
  for (auto *const node : execute_graph.GetDirectNode()) {
    if (!IsConditionalNode(node->GetTypePtr())) {
      continue;
    }
    CanonicalIfAnalysis analysis;
    GE_ASSERT_GRAPH_SUCCESS(AnalyzeIf(*node, analysis));
    // Contract the RT2 SwitchNotify/BranchPivot/BranchDone/WaitAnyone frame into the parent-region If step.
    for (auto *const predecessor : node->GetAllInNodes()) {
      if (IsAdditionalDependencyNode(*predecessor)) {
        AddVirtualDependency(virtual_dependencies, predecessor, node);
      }
    }
    for (auto *const continuation : node->GetAllOutNodes()) {
      if (IsAdditionalDependencyNode(*continuation)) {
        AddVirtualDependency(virtual_dependencies, node, continuation);
      }
    }
    if_analyses.emplace(node, std::move(analysis));
  }

  std::vector<const ge::FastNode *> ordered_nodes;
  GE_ASSERT_GRAPH_SUCCESS(ExecutionOrderCollector().Collect(
      execute_graph, virtual_dependencies, GetExecutionOrderPolicy(program_block.plan_type), ordered_nodes));
  std::unordered_map<const ge::FastNode *, uint32_t> nodes_to_kernel_indices;
  std::unordered_map<const ge::FastNode *, uint32_t> nodes_to_step_indices;
  for (auto *const node : ordered_nodes) {
    const auto step_index = static_cast<uint32_t>(program_block.regions[region_index].steps.size());
    const auto *const type = node->GetTypePtr();
    if (IsConditionalNode(type)) {
      GE_ASSERT_GRAPH_SUCCESS(AppendIf(*node, chain_normalizer, if_analyses.at(node), region_index, program_block));
      nodes_to_step_indices.emplace(node, step_index);
      continue;
    }
    if (IsWhileType(type)) {
      return AppendWhile(*node, execute_graph);
    }
    if (IsSubgraphCall(type)) {
      return AppendSubgraphCall(*node, execute_graph);
    }
    if (IsControlSkeletonNode(type)) {
      continue;
    }
    if (IsExecutableKernel(*node)) {
      uint32_t kernel_index = kInvalidProgramIndex;
      GE_ASSERT_GRAPH_SUCCESS(AppendKernel(*node, chain_normalizer, region_index, program_block, &kernel_index));
      if (kernel_index != kInvalidProgramIndex) {
        nodes_to_step_indices.emplace(node, step_index);
        // Region-local control edges must reach kernel_dependencies: data edges are covered by
        // CollectChainDependencies, but control edges (order-only constraints from lowering, e.g.
        // guarded frees) would otherwise be lost once kernels run concurrently on lanes.
        if (program_block.kernels[kernel_index].impl_type != KernelImplType::kEmptyImpl) {
          for (const auto *const edge : node->GetAllInControlEdgesRef()) {
            if (edge == nullptr) {
              continue;
            }
            const auto producer = nodes_to_kernel_indices.find(edge->src);
            if ((producer != nodes_to_kernel_indices.cend()) && (producer->second != kernel_index)) {
              program_block.kernel_dependencies.push_back({producer->second, kernel_index});
            }
          }
        }
        nodes_to_kernel_indices[node] = kernel_index;
      }
    }
  }
  std::set<std::pair<uint32_t, uint32_t>> step_edges;
  for (const auto &entry : nodes_to_step_indices) {
    for (const auto *const edge : entry.first->GetAllInControlEdgesRef()) {
      if (edge == nullptr) {
        continue;
      }
      const auto predecessor = nodes_to_step_indices.find(edge->src);
      if (predecessor != nodes_to_step_indices.end() && predecessor->second != entry.second) {
        step_edges.emplace(predecessor->second, entry.second);
      }
    }
  }
  auto &step_dependencies = program_block.regions[region_index].step_control_dependencies;
  step_dependencies.reserve(step_edges.size());
  for (const auto &edge : step_edges) {
    step_dependencies.push_back({edge.first, edge.second});
  }
  CollectRestoredLaunchFreeEdges(execute_graph, nodes_to_kernel_indices, program_block);
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ExecutionPlanCollector::AppendKernel(const ge::FastNode &node, const ChainNormalizer &chain_normalizer,
                                                     uint32_t region_index, ProgramBlock &program_block,
                                                     uint32_t *appended_kernel_index) const {
  if (appended_kernel_index != nullptr) {
    *appended_kernel_index = kInvalidProgramIndex;
  }
  uint32_t kernel_index = kInvalidProgramIndex;
  GE_ASSERT_GRAPH_SUCCESS(CollectKernel(node, chain_normalizer, program_block, kernel_index));
  if (program_block.kernels[kernel_index].impl_type == KernelImplType::kEmptyImpl) {
    return ge::GRAPH_SUCCESS;
  }
  ProgramStep step;
  step.kind = ProgramStepKind::kKernel;
  step.kernel_index = kernel_index;
  program_block.regions[region_index].steps.emplace_back(std::move(step));
  if (appended_kernel_index != nullptr) {
    *appended_kernel_index = kernel_index;
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ExecutionPlanCollector::AnalyzeIf(ge::FastNode &node, CanonicalIfAnalysis &analysis) const {
  const auto *const op_desc = node.GetOpDescBarePtr();
  GE_ASSERT_NOTNULL(op_desc);
  GE_ASSERT_TRUE(IsConditionalNode(node.GetTypePtr()));
  GE_ASSERT_TRUE(op_desc->GetSubgraphInstanceNames().size() > 1U,
                 "OM2 canonical If/Case node %s has no branch subgraphs", node.GetNamePtr());
  const auto branch_count = op_desc->GetSubgraphInstanceNames().size() - 1U;
  auto *const cond_graph = ge::FastNodeUtils::GetSubgraphFromNode(&node, 0U);
  GE_ASSERT_NOTNULL(cond_graph);
  auto *const switch_notify = FindUniqueNode(
      *cond_graph, [](const ge::FastNode &candidate) { return IsSwitchNotifyNode(candidate.GetTypePtr()); });
  auto *const wait_anyone =
      FindUniqueNode(*cond_graph, [](const ge::FastNode &candidate) { return IsWaitAnyone(candidate.GetTypePtr()); });
  GE_ASSERT_NOTNULL(switch_notify);
  GE_ASSERT_NOTNULL(wait_anyone);

  std::map<uint32_t, ge::FastNode *> pivots;
  std::map<uint32_t, ge::FastNode *> dones;
  analysis = {};
  analysis.condition_graph = cond_graph;
  analysis.switch_notify = switch_notify;
  analysis.wait_anyone = wait_anyone;
  analysis.selector_to_subgraph.assign(branch_count, kInvalidProgramIndex);
  analysis.branch_entry_node_names.resize(branch_count);
  analysis.branch_exit_node_names.resize(branch_count);
  analysis.guarded_entry_node_names.resize(branch_count);
  analysis.completion_node_names.resize(branch_count);
  analysis.join_node_name = wait_anyone->GetNamePtr();
  for (auto *const predecessor : node.GetAllInNodes()) {
    analysis.parent_predecessor_node_names.emplace_back(predecessor->GetNamePtr());
  }
  for (auto *const continuation : node.GetAllOutNodes()) {
    analysis.parent_continuation_node_names.emplace_back(continuation->GetNamePtr());
  }
  for (auto *const control_node : cond_graph->GetDirectNode()) {
    if (IsBranchPivot(control_node->GetTypePtr())) {
      uint32_t branch_index = 0U;
      GE_ASSERT_GRAPH_SUCCESS(GetBranchIndex(*control_node, branch_count, branch_index));
      GE_ASSERT_TRUE(pivots.emplace(branch_index, control_node).second);
      uint32_t switch_output = 0U;
      GE_ASSERT_GRAPH_SUCCESS(GetSwitchOutputIndex(*control_node, *switch_notify, switch_output));
      GE_ASSERT_TRUE((switch_output > 0U) && (switch_output <= branch_count));
      const auto selector = switch_output - 1U;
      GE_ASSERT_TRUE(analysis.selector_to_subgraph[selector] == kInvalidProgramIndex,
                     "OM2 If/Case node %s has multiple branches for selector %u", node.GetNamePtr(), selector);
      analysis.selector_to_subgraph[selector] = branch_index;
      analysis.branch_entry_node_names[selector] = control_node->GetNamePtr();
    } else if (IsBranchDone(control_node->GetTypePtr())) {
      uint32_t branch_index = 0U;
      GE_ASSERT_GRAPH_SUCCESS(GetBranchIndex(*control_node, branch_count, branch_index));
      GE_ASSERT_TRUE(dones.emplace(branch_index, control_node).second);
    }
  }
  GE_ASSERT_TRUE((pivots.size() == branch_count) && (dones.size() == branch_count));
  for (uint32_t branch_index = 1U; branch_index <= branch_count; ++branch_index) {
    auto *const pivot = pivots.at(branch_index);
    auto *const done = dones.at(branch_index);
    GE_ASSERT_TRUE(HasControlEdge(*pivot, *done) && HasControlEdge(*done, *wait_anyone),
                   "OM2 If/Case node %s branch %u has an incomplete control skeleton", node.GetNamePtr(), branch_index);
    auto *const branch_graph = ge::FastNodeUtils::GetSubgraphFromNode(&node, branch_index);
    GE_ASSERT_NOTNULL(branch_graph);
    auto *const inner_output = FindUniqueNode(
        *branch_graph, [](const ge::FastNode &candidate) { return IsInnerOutput(candidate.GetTypePtr()); });
    GE_ASSERT_NOTNULL(inner_output, "OM2 If/Case node %s branch %u has no InnerNetOutput", node.GetNamePtr(),
                      branch_index);
    auto &guarded_entries = analysis.guarded_entry_node_names[branch_index - 1U];
    auto &completion_nodes = analysis.completion_node_names[branch_index - 1U];
    const auto append_unique_name = [](std::vector<std::string> &names, const char *const name) {
      if (std::find(names.cbegin(), names.cend(), name) == names.cend()) {
        names.emplace_back(name);
      }
    };
    for (auto *const branch_node : branch_graph->GetDirectNode()) {
      if (IsGuardedByPivot(*branch_node)) {
        append_unique_name(guarded_entries, branch_node->GetNamePtr());
      }
      if ((branch_node->GetAllOutNodes().empty()) && !IsInnerOutput(branch_node->GetTypePtr())) {
        append_unique_name(completion_nodes, branch_node->GetNamePtr());
      }
    }
    for (auto *const branch_node : inner_output->GetAllInNodes()) {
      append_unique_name(completion_nodes, branch_node->GetNamePtr());
    }
    for (size_t selector = 0U; selector < analysis.selector_to_subgraph.size(); ++selector) {
      if (analysis.selector_to_subgraph[selector] == branch_index) {
        analysis.branch_exit_node_names[selector] = done->GetNamePtr();
      }
    }
  }
  for (size_t selector = 0U; selector < analysis.selector_to_subgraph.size(); ++selector) {
    GE_ASSERT_TRUE(analysis.selector_to_subgraph[selector] != kInvalidProgramIndex,
                   "OM2 If/Case node %s has no branch for selector %zu", node.GetNamePtr(), selector);
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ExecutionPlanCollector::AppendIf(const ge::FastNode &node, const ChainNormalizer &chain_normalizer,
                                                 const CanonicalIfAnalysis &analysis, uint32_t region_index,
                                                 ProgramBlock &program_block) const {
  std::vector<uint32_t> input_chain_indices;
  GE_ASSERT_GRAPH_SUCCESS(chain_normalizer.GetInputChainIndices(node, input_chain_indices));
  GE_ASSERT_TRUE(!input_chain_indices.empty(), "OM2 If node %s has no selector input", node.GetNamePtr());

  ProgramStep step;
  step.kind = ProgramStepKind::kIf;
  step.if_info.execution_node_name = node.GetNamePtr();
  step.condition_region_index = static_cast<uint32_t>(program_block.regions.size());
  step.if_info.condition_region_index = step.condition_region_index;
  std::vector<uint32_t> condition_input_chain_indices;
  GE_ASSERT_GRAPH_SUCCESS(
      chain_normalizer.GetInputChainIndices(*analysis.switch_notify, condition_input_chain_indices));
  step.if_info.selector_chain_index =
      condition_input_chain_indices.empty() ? input_chain_indices[0U] : condition_input_chain_indices[0U];
  step.if_info.selector_value_type = Om2ValueType::kUInt32T;
  step.if_info.has_inner_data_control_edges = HasInnerDataControlEdges(*analysis.condition_graph);
  step.if_info.merge_info.join_node_name = analysis.join_node_name;
  step.if_info.merge_info.branch_exit_node_names = analysis.branch_exit_node_names;
  step.if_info.parent_predecessor_node_names = analysis.parent_predecessor_node_names;
  step.if_info.parent_continuation_node_names = analysis.parent_continuation_node_names;
  program_block.regions.push_back({step.if_info.condition_region_index, analysis.condition_graph->GetName(), {}});
  GE_ASSERT_GRAPH_SUCCESS(
      CollectRegion(*analysis.condition_graph, chain_normalizer, step.if_info.condition_region_index, program_block));
  for (size_t selector = 0U; selector < analysis.selector_to_subgraph.size(); ++selector) {
    const auto branch_index = analysis.selector_to_subgraph[selector];
    auto *const branch_graph = ge::FastNodeUtils::GetSubgraphFromNode(&node, branch_index);
    GE_ASSERT_NOTNULL(branch_graph, "OM2 If node %s has no subgraph for selector %zu", node.GetNamePtr(), selector);
    step.if_info.has_inner_data_control_edges =
        step.if_info.has_inner_data_control_edges || HasInnerDataControlEdges(*branch_graph);
    const auto branch_region_index = static_cast<uint32_t>(program_block.regions.size());
    program_block.regions.push_back({branch_region_index, branch_graph->GetName(), {}});
    GE_ASSERT_GRAPH_SUCCESS(CollectRegion(*branch_graph, chain_normalizer, branch_region_index, program_block));
    IfProgramInfo::Branch branch{static_cast<uint32_t>(selector),
                                 branch_region_index,
                                 analysis.branch_entry_node_names[selector],
                                 analysis.branch_exit_node_names[selector],
                                 {},
                                 {}};
    GE_ASSERT_TRUE((branch_index > 0U) && (branch_index <= analysis.guarded_entry_node_names.size()));
    branch.guarded_entry_node_names = analysis.guarded_entry_node_names[branch_index - 1U];
    branch.completion_node_names = analysis.completion_node_names[branch_index - 1U];
    step.if_info.branches.emplace_back(std::move(branch));
  }
  program_block.regions[region_index].steps.emplace_back(std::move(step));
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ExecutionPlanCollector::AppendWhile(const ge::FastNode &node,
                                                    const ge::ExecuteGraph &execute_graph) const {
  GELOGE(ge::GRAPH_FAILED,
         "OM2 region %s contains unsupported While node %s: ProgramBody condition semantics "
         "are not available",
         execute_graph.GetName().c_str(), node.GetNamePtr());
  return ge::GRAPH_FAILED;
}

ge::graphStatus ExecutionPlanCollector::AppendSubgraphCall(const ge::FastNode &node,
                                                           const ge::ExecuteGraph &execute_graph) const {
  GELOGE(ge::GRAPH_FAILED, "OM2 region %s contains unsupported SubgraphCall node %s", execute_graph.GetName().c_str(),
         node.GetNamePtr());
  return ge::GRAPH_FAILED;
}
}  // namespace om2
}  // namespace gert
