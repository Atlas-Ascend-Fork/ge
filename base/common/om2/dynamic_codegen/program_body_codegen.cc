/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "common/om2/dynamic_codegen/makefile_emitter.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"
#include "om2_dynamic_asset_metadata.h"
#include "common/om2/dynamic_codegen/plan_emitter.h"
#include "common/om2/dynamic_codegen/exec_emitter.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <utility>

#include "securec.h"
#include "common/checker.h"
#include "base/runtime/runtime_attrs_def.h"
#include "exe_graph/runtime/compute_node_info.h"
#include "exe_graph/runtime/context_extend.h"
#include "exe_graph/runtime/continuous_buffer.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "framework/runtime/model_desc.h"
#include "framework/common/debug/ge_log.h"
#include "framework/common/gert_model_data_utils.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/engine/aicore/resolve_func_handle_kernel_code_builder.h"
#include "common/om2/dynamic_codegen/multithread_program_plan.h"
#include "common/om2/dynamic_codegen/prepare/compute_node_info_validation.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/kernel_tags.h"

namespace ge {
std::string_view GetOm2ModelApiHeader();
std::string_view GetOm2ModelApiUtilsHeader();
std::string_view GetOm2KernelBinHeader();
std::string_view GetOm2HostResourceHeader();
}  // namespace ge

namespace gert {
namespace om2 {
namespace codegen_detail {
struct RawShape {
  size_t dim_num;
  int64_t dims[gert::Shape::kMaxDimNum];
  uint8_t reserved[40];
};

struct RawExpandDimsType {
  uint64_t bits;
  uint8_t reserved[40];
};

struct RawStorageFormat {
  int32_t origin_format;
  int32_t storage_format;
  RawExpandDimsType expand_dims_type;
  uint8_t reserved[40];
};

struct RawStorageShape {
  RawShape origin_shape;
  RawShape storage_shape;
  uint8_t reserved[40];
};

struct RawShapeRange {
  RawShape min;
  RawShape max;
};

struct RawModelIoDesc {
  const ge::char_t *name;
  int32_t data_type;
  RawStorageFormat format;
  RawStorageShape shape;
  RawShapeRange storage_shape_range;
  RawShapeRange origin_shape_range;
  RawShape aipp_shape;
};

struct RawContinuousVector {
  size_t capacity;
  size_t size;
  uint8_t reserved[40];
  uint8_t elements[8];
};

struct RawModelDesc {
  void *space_registries;
  const ge::char_t *file_constant_weight_dir;
  size_t input_num;
  size_t output_num;
  size_t reusable_stream_num;
  size_t reusable_event_num;
  size_t reusable_notify_num;
  size_t attached_stream_num;
  RawContinuousVector model_io_descs;
};

static_assert(sizeof(RawModelIoDesc) == sizeof(gert::ModelIoDesc), "ModelIoDesc layout changed");
static_assert(sizeof(RawModelDesc) == sizeof(gert::ModelDesc), "ModelDesc layout changed");

const gert::ContinuousBuffer *AsContinuousBuffer(const std::vector<uint8_t> &bytes) {
  if (bytes.size() < sizeof(gert::ContinuousBuffer)) {
    return nullptr;
  }
  const auto *buffer = reinterpret_cast<const gert::ContinuousBuffer *>(bytes.data());
  return buffer->GetTotalLength() == bytes.size() ? buffer : nullptr;
}

bool ResolveBufferString(const gert::ContinuousBuffer &buffer, const size_t id, std::string *value = nullptr) {
  size_t size = 0U;
  const auto *data = buffer.Get<char>(id, size);
  if ((data == nullptr) || (size == 0U) || (data[size - 1U] != '\0')) {
    return false;
  }
  if (value != nullptr) {
    value->assign(data, size - 1U);
  }
  return true;
}

TensorDescCodegenInfo CollectTensorDesc(const gert::CompileTimeTensorDesc &desc) {
  const auto expand_dims_type = desc.GetExpandDimsType();
  uint64_t mask = 0U;
  for (uint64_t i = 0U; i < expand_dims_type.GetFullSize(); ++i) {
    if (expand_dims_type.IsExpandIndex(i)) {
      mask |= (1ULL << i);
    }
  }
  return {static_cast<int32_t>(desc.GetDataType()),
          static_cast<int32_t>(desc.GetOriginFormat()),
          static_cast<int32_t>(desc.GetStorageFormat()),
          expand_dims_type.GetFullSize(),
          mask,
          desc.IsExist()};
}

ShapeCodegenInfo CollectRawShape(const RawShape &shape) {
  ShapeCodegenInfo info;
  info.dim_num = shape.dim_num;
  if (shape.dim_num <= gert::Shape::kMaxDimNum) {
    info.dims.assign(shape.dims, shape.dims + shape.dim_num);
  } else if (shape.dim_num == std::numeric_limits<size_t>::max()) {
    info.dims.push_back(shape.dims[0]);
  }
  return info;
}

ModelIoCodegenInfo CollectModelIo(const RawModelIoDesc &desc, const gert::ContinuousBuffer &model_desc_buffer) {
  ModelIoCodegenInfo info;
  const auto name_id = reinterpret_cast<size_t>(desc.name);
  (void)ResolveBufferString(model_desc_buffer, name_id, &info.name);
  info.data_type = desc.data_type;
  info.storage_format = desc.format.storage_format;
  info.origin_format = desc.format.origin_format;
  info.storage_shape = CollectRawShape(desc.shape.storage_shape);
  info.origin_shape = CollectRawShape(desc.shape.origin_shape);
  info.storage_shape_range.min = CollectRawShape(desc.storage_shape_range.min);
  info.storage_shape_range.max = CollectRawShape(desc.storage_shape_range.max);
  info.origin_shape_range.min = CollectRawShape(desc.origin_shape_range.min);
  info.origin_shape_range.max = CollectRawShape(desc.origin_shape_range.max);
  info.aipp_shape = CollectRawShape(desc.aipp_shape);
  return info;
}

namespace {
bool DecodeComputeNodePorts(const gert::ComputeNodeInfo &info, ComputeNodeCodegenInfo &output) {
  output.input_instances.reserve(info.GetIrInputsNum());
  output.output_instances.reserve(info.GetIrOutputsNum());
  output.input_descs.reserve(info.GetInputsNum());
  output.output_descs.reserve(info.GetOutputsNum());
  for (size_t index = 0U; index < info.GetIrInputsNum(); ++index) {
    const auto *anchor = info.GetInputInstanceInfo(index);
    if (anchor == nullptr) {
      return false;
    }
    output.input_instances.push_back({anchor->GetInstanceStart(), anchor->GetInstanceNum()});
  }
  for (size_t index = 0U; index < info.GetIrOutputsNum(); ++index) {
    const auto *anchor = info.GetOutputInstanceInfo(index);
    if (anchor == nullptr) {
      return false;
    }
    output.output_instances.push_back({anchor->GetInstanceStart(), anchor->GetInstanceNum()});
  }
  for (size_t index = 0U; index < info.GetInputsNum(); ++index) {
    const auto *desc = info.GetInputTdInfo(index);
    if (desc == nullptr) {
      return false;
    }
    output.input_descs.push_back(CollectTensorDesc(*desc));
  }
  for (size_t index = 0U; index < info.GetOutputsNum(); ++index) {
    const auto *desc = info.GetOutputTdInfo(index);
    if (desc == nullptr) {
      return false;
    }
    output.output_descs.push_back(CollectTensorDesc(*desc));
  }
  return true;
}

bool DecodeComputeNodeResources(const gert::ContinuousBuffer &buffer, const gert::ContinuousBuffer &compute_infos,
                                std::vector<ComputeNodeCodegenInfo> &output) {
  output.reserve(compute_infos.GetNum());
  for (size_t i = 0U; i < compute_infos.GetNum(); ++i) {
    size_t record_size = 0U;
    const auto *info = compute_infos.Get<gert::ComputeNodeInfo>(i, record_size);
    if (info == nullptr || record_size < sizeof(gert::ComputeNodeInfo)) {
      return false;
    }
    ComputeNodeCodegenInfo codegen_info;
    const auto name_id = reinterpret_cast<size_t>(info->GetNodeName());
    const auto type_id = reinterpret_cast<size_t>(info->GetNodeType());
    if (!ResolveBufferString(buffer, name_id, &codegen_info.node_name) ||
        !ResolveBufferString(buffer, type_id, &codegen_info.node_type)) {
      return false;
    }
    size_t attrs_size = 0U;
    if (!ValidateComputeNodeInfo(*info, record_size, attrs_size)) {
      return false;
    }
    const auto *const attrs = reinterpret_cast<const uint8_t *>(info->GetAttrs());
    codegen_info.attrs.assign(attrs, attrs + attrs_size);
    if (!DecodeComputeNodePorts(*info, codegen_info)) {
      return false;
    }
    output.emplace_back(std::move(codegen_info));
  }

  return true;
}

bool ValidateKernelExtendResources(const gert::ContinuousBuffer &buffer, const gert::ContinuousBuffer &kernel_infos) {
  for (size_t i = 0U; i < kernel_infos.GetNum(); ++i) {
    const auto *info = kernel_infos.Get<gert::KernelExtendInfo>(i);
    if (info == nullptr) {
      return false;
    }
    if (!ResolveBufferString(buffer, reinterpret_cast<size_t>(info->GetKernelName())) ||
        !ResolveBufferString(buffer, reinterpret_cast<size_t>(info->GetKernelType()))) {
      return false;
    }
  }

  return true;
}

bool DecodeModelDescription(const gert::ContinuousBuffer &model_desc_buffer, ModelDescCodegenInfo &output) {
  size_t model_desc_size = 0U;
  const auto *model_desc = model_desc_buffer.Get<RawModelDesc>(model_desc_buffer.GetNum() - 1U, model_desc_size);
  if (model_desc == nullptr || model_desc_size < sizeof(RawModelDesc)) {
    return false;
  }
  const size_t max_io_count = (model_desc_size - sizeof(RawModelDesc)) / sizeof(RawModelIoDesc);
  if (model_desc->input_num > max_io_count || model_desc->output_num > max_io_count - model_desc->input_num) {
    return false;
  }
  output.reusable_stream_num = model_desc->reusable_stream_num;
  output.reusable_event_num = model_desc->reusable_event_num;
  output.reusable_notify_num = model_desc->reusable_notify_num;
  output.attached_stream_num = model_desc->attached_stream_num;
  // The first descriptor starts at the ContinuousVector's inline element slot.
  const auto *io_descs = reinterpret_cast<const RawModelIoDesc *>(model_desc->model_io_descs.elements);
  output.inputs.reserve(model_desc->input_num);
  output.outputs.reserve(model_desc->output_num);
  for (size_t i = 0U; i < model_desc->input_num; ++i) {
    output.inputs.emplace_back(CollectModelIo(io_descs[i], model_desc_buffer));
  }
  for (size_t i = 0U; i < model_desc->output_num; ++i) {
    output.outputs.emplace_back(CollectModelIo(io_descs[model_desc->input_num + i], model_desc_buffer));
  }
  return true;
}

}  // namespace

bool BuildStructuredResources(const ModelResourceInfo &resources, StructuredResourceCodegenInfo &output) {
  const auto *buffer = AsContinuousBuffer(resources.buffer);
  const auto *compute_infos = AsContinuousBuffer(resources.compute_node_infos);
  const auto *kernel_infos = AsContinuousBuffer(resources.kernel_extend_infos);
  const auto *model_desc_buffer = AsContinuousBuffer(resources.model_desc);
  if ((buffer == nullptr) || (compute_infos == nullptr) || (kernel_infos == nullptr) ||
      (model_desc_buffer == nullptr) || (model_desc_buffer->GetNum() == 0U)) {
    return false;
  }

  for (size_t i = 0U; i < buffer->GetNum(); ++i) {
    if (!ResolveBufferString(*buffer, i)) {
      return false;
    }
  }

  return DecodeComputeNodeResources(*buffer, *compute_infos, output.compute_node_infos) &&
         ValidateKernelExtendResources(*buffer, *kernel_infos) &&
         DecodeModelDescription(*model_desc_buffer, output.model_desc);
}

void CollectObservedProgress(const MultiThreadProgramPlan &plan,
                             std::set<std::pair<size_t, uint32_t>> &observed_progress) {
  const auto collect = [&observed_progress](const std::vector<StaticWorkerPlan> &workers) {
    for (size_t lane = 0U; lane < workers.size(); ++lane) {
      for (const auto &unit : workers[lane].units) {
        if (unit.publishes_launch_progress) {
          observed_progress.emplace(lane, unit.progress);
        }
        for (const auto &wait : unit.waits) {
          observed_progress.emplace(wait.worker_index, wait.progress);
        }
      }
    }
  };
  collect(plan.workers);
  for (const auto &dispatch : plan.branch_dispatches) {
    for (const auto &branch : dispatch.branches) {
      collect(branch.workers);
    }
  }
}

namespace {
bool DescribeKernelForCodegen(const KernelProgramInfo &kernel, const DynamicProgramModel &model,
                              DynamicKernelCodegenInfo &codegen_info) {
  bool valid = true;
  if (kernel.impl_type == KernelImplType::kCodegenImpl) {
    if (kernel.code_builder == nullptr) {
      valid = false;
    } else {
      auto &desc = codegen_info.description;
      if (kernel.code_builder->DescribeKernel(desc) != ge::GRAPH_SUCCESS || !IsValidKernelDesc(desc) ||
          std::any_of(desc.chains.begin(), desc.chains.end(),
                      [&model](uint32_t id) { return id >= model.chains.size(); })) {
        valid = false;
      }
    }
  }
  if (kernel.output_policy == OutputCreatePolicy::kCodegenImpl) {
    if (kernel.code_builder == nullptr) {
      valid = false;
    } else {
      codegen_info.output_init = kernel.code_builder->GetOutputInitSpec();
      const auto *desc = codegen_info.output_init.initializer;
      if (desc == nullptr || !IsCppIdentifier(desc->symbol) ||
          (!desc->per_output && codegen_info.output_init.chain_index >= model.graph_chain_count)) {
        valid = false;
      }
    }
  }
  return valid;
}

bool ValidatePrivateOperands(const CodegenKernelDesc &desc, size_t base, bool is_main, std::vector<bool> &seen) {
  if (desc.helper != kResolveHelper) {
    return std::all_of(desc.chains.begin(), desc.chains.end(), [base](uint32_t id) { return id < base; });
  }
  if (!is_main || desc.chains.size() != kCacheOperand + 1U || desc.const_args.size() != 1U ||
      !std::holds_alternative<bool>(desc.const_args.front()) || desc.needs_runtime || desc.needs_padding ||
      desc.pass_chains_as_pairs ||
      !std::all_of(desc.chains.begin(), desc.chains.begin() + kCacheOperand,
                   [base](uint32_t id) { return id < base; })) {
    return false;
  }
  const auto id = desc.chains[kCacheOperand];
  if (id < base || id - base >= seen.size() || seen[id - base]) {
    return false;
  }
  if (desc.requirements.size == 0U ||
      !std::any_of(desc.requirements.data, desc.requirements.data + desc.requirements.size, [](const auto &item) {
        return item.action == KernelSourceAction::kAsset && item.unit == KernelTranslationUnit::kModel &&
               item.name == asset_paths::om2_dyn_resolve_func_handle;
      })) {
    return false;
  }
  seen[id - base] = true;
  return true;
}

bool ValidatePrivateChainOwners(const DynamicProgramModel &model) {
  if (!model.codegen_valid) {
    return false;
  }
  std::vector<bool> seen(model.chains.size() - model.graph_chain_count, false);
  for (const auto *phase : {&model.init, &model.main, &model.deinit}) {
    for (const auto &kernel : *phase) {
      if (kernel.impl_type == KernelImplType::kCodegenImpl &&
          !ValidatePrivateOperands(kernel.description, model.graph_chain_count, phase == &model.main, seen)) {
        return false;
      }
    }
  }
  return std::all_of(seen.begin(), seen.end(), [](bool used) { return used; });
}

bool ValidateGraphChainReferences(const ProgramInfo &program, size_t base) {
  for (const auto *block : {&program.init, &program.main, &program.deinit}) {
    for (const auto &region : block->regions) {
      for (const auto &step : region.steps) {
        if (step.kind == ProgramStepKind::kIf && step.if_info.selector_chain_index >= base) {
          return false;
        }
      }
    }
  }
  for (size_t i = 0U; i < base; ++i) {
    if (program.chains[i].index >= base) {
      return false;
    }
  }
  if (std::any_of(program.binary_resource_keys.begin(), program.binary_resource_keys.end(),
                  [base](const auto &item) { return item.first >= base; })) {
    return false;
  }
  return std::all_of(program.custom_const_chains.begin(), program.custom_const_chains.end(),
                     [base](const auto &chain) { return chain.chain_index < base; }) &&
         std::all_of(program.exec_const_entries.begin(), program.exec_const_entries.end(),
                     [base](const auto &entry) { return entry.chain_index < base; });
}

std::vector<uint32_t> PortChainIds(const std::vector<KernelPortInfo> &ports) {
  std::vector<uint32_t> ids;
  ids.reserve(ports.size());
  for (const auto &port : ports) {
    ids.push_back(port.chain_index);
  }
  return ids;
}

void AppendKernelDescriptions(const std::vector<KernelProgramInfo> &kernels, DynamicProgramModel &model,
                              std::vector<DynamicKernelCodegenInfo> &output) {
  output.reserve(output.size() + kernels.size());
  for (size_t index = 0; index < kernels.size(); ++index) {
    const auto &kernel = kernels[index];
    DynamicKernelCodegenInfo codegen_info{kernel.execution_node_name,
                                          kernel.kernel_type,
                                          PortChainIds(kernel.inputs),
                                          PortChainIds(kernel.outputs),
                                          kernel.compute_node_index,
                                          kernel.output_policy,
                                          kernel.impl_type,
                                          {},
                                          kernel.is_custom_kernel};
    if (!DescribeKernelForCodegen(kernel, model, codegen_info)) {
      model.codegen_valid = false;
    }
    output.emplace_back(std::move(codegen_info));
  }
}

void BuildMainThreadPlan(const ProgramInfo &program_info, const ProgramBodyCodegenOption &option,
                         DynamicProgramModel &model) {
  if (option.thread_num > 1U) {
    std::vector<ExecTaskType> kernel_types;
    kernel_types.reserve(program_info.main.kernels.size());
    for (const auto &kernel : program_info.main.kernels) {
      const auto &key = kernel.is_custom_kernel ? kernel.execution_node_name : kernel.kernel_type;
      const auto task_type = ClassifyKernelTask(key.c_str(), option.thread_num);
      kernel_types.push_back(task_type);
      GELOGD("[OM2][ProgramBody] kernel_index=%zu kernel_type=%s node_name=%s exec_task_type=%u",
             kernel_types.size() - 1U, kernel.kernel_type.c_str(), kernel.execution_node_name.c_str(),
             static_cast<uint32_t>(task_type));
    }
    model.main_multithread_enabled =
        BuildMultiThreadProgramPlan(program_info.main, kernel_types, option.thread_num, model.main_multithread_plan);
    if (model.main_multithread_enabled) {
      CollectObservedProgress(model.main_multithread_plan, model.observed_progress);
      for (const auto kernel : model.main_multithread_plan.upgraded_hold_addr_free_kernels) {
        model.main[kernel].kernel_type += "HoldAddr";
      }
      GELOGI("[OM2][ProgramBody] Removed Launch-to-Free waits=%zu, candidates=%zu, deferred_branch_free_edges=%zu",
             model.main_multithread_plan.removed_launch_free_edges, program_info.main.restored_launch_free_edges.size(),
             model.main_multithread_plan.deferred_branch_free_edges);
      GELOGI(
          "[OM2][ProgramBody] Main execution mode=static_multithread, requested_threads=%zu, worker_count=%zu, "
          "plan_type=%u",
          option.thread_num, model.main_multithread_plan.workers.size(),
          static_cast<uint32_t>(program_info.main.plan_type));
    }
  }
  if (!model.main_multithread_enabled) {
    GELOGI("[OM2][ProgramBody] Main execution mode=serial, requested_threads=%zu, plan_type=%u", option.thread_num,
           static_cast<uint32_t>(program_info.main.plan_type));
  }
}

}  // namespace

DynamicProgramModel BuildDynamicProgramModel(const ProgramInfo &program_info, const ProgramBodyCodegenOption &option) {
  DynamicProgramModel model;
  model.codegen_valid = GetKernelPrivateChainBase(program_info.chains, model.graph_chain_count);
  model.codegen_valid = model.codegen_valid && ValidateGraphChainReferences(program_info, model.graph_chain_count);
  model.exec_const_entries = program_info.exec_const_entries;
  model.exec_const_total_size = program_info.exec_const_blob.size();
  model.exec_const_hash = program_info.exec_const_hash;
  model.exec_const_arena_size = program_info.exec_const_arena_size;
  model.structured_resources_valid = BuildStructuredResources(program_info.resources, model.structured_resources);
  model.chains.reserve(program_info.chains.size());
  for (const auto &chain : program_info.chains) {
    const auto binary_key = program_info.binary_resource_keys.find(chain.index);
    model.chains.push_back(
        {chain.index, chain.source_kind, chain.binding_phase, chain.binding_kind, chain.source_index,
         binary_key == program_info.binary_resource_keys.cend() ? std::string() : binary_key->second});
  }
  model.custom_const_chains = program_info.custom_const_chains;
  AppendKernelDescriptions(program_info.init.kernels, model, model.init);
  AppendKernelDescriptions(program_info.main.kernels, model, model.main);
  AppendKernelDescriptions(program_info.deinit.kernels, model, model.deinit);
  model.codegen_valid = ValidatePrivateChainOwners(model);
  model.main_plan_type = program_info.main.plan_type;
  model.main_regions = program_info.main.regions;
  model.main_root_region_index = program_info.main.root_region_index;
  BuildMainThreadPlan(program_info, option, model);
  if (!model.main_multithread_enabled && program_info.has_serial_fused_groups) {
    model.serial_fused_groups = program_info.serial_fused_groups;
  }
  model.main_fused_groups = AnalyzeFusableGroups(model);
  CollectFusedMemberKernels(model.main_fused_groups, model, model.main_fused_member_kernels);
  BuildSharedExecPlan(model);
  for (const auto &group : model.main_fused_groups) {
    GELOGI("[OM2][ProgramBody] fused group region=%u steps=[%zu,%zu) chains=%zu group=%s", group.region_index,
           group.step_begin, group.step_end, group.localized_chains.size(), group.group_name.c_str());
  }
  return model;
}

namespace {
struct ExecutableBindings {
  RuntimeBindingSources runtime;
  std::vector<uint32_t> model_input_chains;
  std::vector<uint32_t> model_output_chains;
  bool has_ge_kernel_bins = false;
};

struct ExecutableSourceParts {
  PlanArrays arrays;
  DirectMainRuns direct_runs;
  std::string custom_const_chain_ref;
  std::string main_kernel_calls;
  std::string multithread_support;
  std::string output_view;
  std::string output_table;
  std::string output_initializers;
  std::string kernel_impl_support;
  std::string bound_support;
  bool calibrate_tensor_padding = false;
};

using OrderedChains = std::vector<std::pair<int64_t, uint32_t>>;

struct BindingBucket {
  ChainBindingKind kind;
  ChainBindingPhase phase;
  std::vector<uint32_t> &destination;
  OrderedChains ordered;
};

void PublishBindingChains(OrderedChains &ordered, std::vector<uint32_t> &destination) {
  std::sort(ordered.begin(), ordered.end());
  destination.reserve(ordered.size());
  for (const auto &item : ordered) {
    destination.push_back(item.second);
  }
}

bool ValidateModelIoBindings(const DynamicProgramModel &program_model, const OrderedChains &inputs,
                             const OrderedChains &outputs) {
  if (outputs.size() != program_model.structured_resources.model_desc.outputs.size()) {
    std::ostringstream output_chain_debug;
    for (const auto &item : outputs) {
      output_chain_debug << " [" << item.first << ":" << item.second << "]";
    }
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] model output chains:%s", output_chain_debug.str().c_str());
  }
  if (inputs.size() != program_model.structured_resources.model_desc.inputs.size() ||
      outputs.size() != program_model.structured_resources.model_desc.outputs.size()) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] model I/O chain count mismatch: inputs %zu/%zu outputs %zu/%zu",
           inputs.size(), program_model.structured_resources.model_desc.inputs.size(), outputs.size(),
           program_model.structured_resources.model_desc.outputs.size());
    return false;
  }
  for (const auto *ordered : {&inputs, &outputs}) {
    for (size_t index = 0U; index < ordered->size(); ++index) {
      if ((*ordered)[index].first != static_cast<int64_t>(index)) {
        GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] model I/O chain source indices are not contiguous");
        return false;
      }
    }
  }
  return true;
}

bool CollectExecutableBindings(const DynamicProgramModel &program_model, ExecutableBindings &bindings) {
  auto &runtime = bindings.runtime;
  BindingBucket buckets[] = {
      {ChainBindingKind::kStream, ChainBindingPhase::kLoad, runtime.stream_chains, {}},
      {ChainBindingKind::kExternalAllocator, ChainBindingPhase::kLoad, runtime.external_allocator_chains, {}},
      {ChainBindingKind::kModelDesc, ChainBindingPhase::kLoad, runtime.model_desc_chains, {}},
      {ChainBindingKind::kSpaceRegistry, ChainBindingPhase::kLoad, runtime.space_registry_chains, {}},
      {ChainBindingKind::kCustomOpRegistry, ChainBindingPhase::kLoad, runtime.custom_op_registry_chains, {}},
      {ChainBindingKind::kOuterWeightMem, ChainBindingPhase::kLoad, runtime.outer_weight_mem_chains, {}},
      {ChainBindingKind::kRtSession, ChainBindingPhase::kLoad, runtime.rt_session_chains, {}},
      {ChainBindingKind::kNotifies, ChainBindingPhase::kRun, runtime.notify_chains, {}},
      {ChainBindingKind::kRuntimeEvents, ChainBindingPhase::kRun, runtime.event_chains, {}}};
  OrderedChains inputs;
  OrderedChains outputs;
  for (const auto &chain : program_model.chains) {
    if (chain.source_kind == ChainSourceKind::kModelInput) {
      inputs.emplace_back(chain.source_index, chain.index);
    } else if (chain.source_kind == ChainSourceKind::kModelOutput) {
      outputs.emplace_back(chain.source_index, chain.index);
    } else if (chain.source_kind == ChainSourceKind::kSessionId) {
      runtime.session_id_chains.push_back(chain.index);
    }
    if (chain.binding_phase == ChainBindingPhase::kNone) {
      continue;
    }
    for (auto &bucket : buckets) {
      if (chain.binding_kind == bucket.kind && chain.binding_phase == bucket.phase) {
        bucket.ordered.emplace_back(chain.source_index, chain.index);
        break;
      }
    }
    if (chain.binding_phase == ChainBindingPhase::kLoad &&
        (chain.binding_kind == ChainBindingKind::kBinary || chain.binding_kind == ChainBindingKind::kGeKernelBinary)) {
      const bool ge_kernel_bin = chain.binding_kind == ChainBindingKind::kGeKernelBinary;
      runtime.binary_bindings.push_back({chain.index, chain.resource_key, ge_kernel_bin});
      bindings.has_ge_kernel_bins = bindings.has_ge_kernel_bins || ge_kernel_bin;
    }
  }
  if (CollectHostTensorBindings(program_model, runtime.host_tensor_bindings) != ge::GRAPH_SUCCESS) {
    return false;
  }
  for (auto &bucket : buckets) {
    PublishBindingChains(bucket.ordered, bucket.destination);
  }
  PublishBindingChains(inputs, bindings.model_input_chains);
  PublishBindingChains(outputs, bindings.model_output_chains);
  return ValidateModelIoBindings(program_model, inputs, outputs);
}

bool PrepareSourceRequirements(const DynamicProgramModel &program_model, const ExecutableBindings &bindings,
                               RuntimeSourceRequirements &requirements, ExecutableSourceParts &parts) {
  if (bindings.has_ge_kernel_bins) {
    requirements.AddKernelBins();
  }
  for (const auto *kernels : {&program_model.init, &program_model.main, &program_model.deinit}) {
    for (const auto &kernel : *kernels) {
      if (kernel.output_policy == OutputCreatePolicy::kCodegenImpl &&
          !requirements.Add(kernel.output_init.initializer->requirements)) {
        return false;
      }
      if (kernel.impl_type == KernelImplType::kCodegenImpl && !requirements.Add(kernel.description.requirements)) {
        return false;
      }
    }
  }
  parts.custom_const_chain_ref = EmitCustomConstChainRef(program_model, parts.arrays, requirements);
  if (!program_model.custom_const_chains.empty() && parts.custom_const_chain_ref.empty()) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] failed to emit %zu Const chain references",
           program_model.custom_const_chains.size());
    return false;
  }

  return true;
}

bool PrepareExecutionSource(const DynamicProgramModel &program_model, ExecutableSourceParts &parts) {
  const auto needs_tensor_padding = [](const auto &kernels) {
    return std::any_of(kernels.begin(), kernels.end(), [](const auto &kernel) {
      return kernel.impl_type == KernelImplType::kCodegenImpl && kernel.description.needs_padding;
    });
  };
  parts.calibrate_tensor_padding = needs_tensor_padding(program_model.init) ||
                                   needs_tensor_padding(program_model.main) ||
                                   needs_tensor_padding(program_model.deinit);
  if (program_model.main_multithread_enabled) {
    parts.main_kernel_calls = "    OM2_ASSERT_SUCCESS(RunMainWorkers());\n";
  } else if (!EmitMainProgramCalls(program_model, parts.direct_runs, parts.main_kernel_calls)) {
    GELOGE(ge::GRAPH_FAILED,
           "[OM2][ProgramBody] failed to emit main calls: plan %u root %u regions %zu steps(root) %zu",
           static_cast<uint32_t>(program_model.main_plan_type), program_model.main_root_region_index,
           program_model.main_regions.size(),
           (program_model.main_root_region_index < program_model.main_regions.size())
               ? program_model.main_regions[program_model.main_root_region_index].steps.size()
               : 0U);
    return false;
  }
  parts.multithread_support = EmitMultiThreadProgramSupport(program_model);
  if (program_model.main_multithread_enabled && parts.multithread_support.empty()) {
    return false;
  }
  parts.output_table = EmitLoadOutputInit(program_model, parts.output_view, parts.output_initializers);
  if (parts.output_initializers.empty()) {
    return false;
  }
  parts.kernel_impl_support = EmitKernelImplSupport(program_model);
  parts.bound_support = EmitBoundExecSupport(program_model);
  if (!program_model.shared_bodies.empty() && parts.bound_support.empty()) {
    return false;
  }
  return true;
}

std::string EmitRunSetup(const ProgramBodyCodegenOption &option) {
  std::ostringstream defines;
  if (option.set_deterministic_level) {
    defines << "#define OM2_RUNTIME_DETERMINISTIC_LEVEL " << option.deterministic_level << "LL\n";
  }
  if (option.stream_cube_cores > 0) {
    defines << "#define OM2_RUNTIME_CUBE_CORES " << option.stream_cube_cores << "U\n";
  }
  if (option.stream_vector_cores > 0) {
    defines << "#define OM2_RUNTIME_VECTOR_CORES " << option.stream_vector_cores << "U\n";
  }
  return defines.str();
}

void EmitModelPreamble(const DynamicProgramModel &program_model, const GeneratedProgramSources &sources,
                       std::ostringstream &source) {
  source << "#define OM2_MODEL_MULTITHREAD " << (program_model.main_multithread_enabled ? "1\n" : "0\n");
  if (program_model.main_multithread_enabled) {
    if (!program_model.main_multithread_plan.branch_dispatches.empty()) {
      source << "#define OM2_MODEL_MT_BRANCHES 1\n";
    }
    if (program_model.main_multithread_plan.RequiresSubmissionWait()) {
      source << "#define OM2_MODEL_MT_SUBMISSIONS 1\n";
    }
  }
  source << EmitModelIncludes(sources) << sources.Includes(SourceIncludeStage::kModelKernel)
         << sources.Includes(SourceIncludeStage::kModelBase) << "\nnamespace om2 {\nnamespace {\n";
}

bool EmitModelTables(const DynamicProgramModel &program_model, const ExecutableBindings &bindings,
                     ExecutableSourceParts &parts, std::ostringstream &ss) {
  std::string metadata_initializer;
  EmitStructuredResources(program_model, bindings.model_input_chains, bindings.model_output_chains,
                          metadata_initializer, parts.arrays);
  const auto program_initializer = EmitProgramInitializer(program_model, ss);
  if (program_initializer.empty()) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] invalid kernel ports, chain, implementation, or output policy");
    return false;
  }
  const auto binding_initializer = EmitRuntimeBindingInitializer(bindings.runtime, parts.arrays);
  ss << parts.arrays.Source() << parts.output_table << parts.direct_runs.tables.str()
     << "}  // namespace\n\nstruct OM2_PRIVATE ModelTables {\n"
     << EmitExecConstTable(program_model) << "  inline static const Om2ModelDef kOm2Model = {\n    "
     << metadata_initializer << ",\n    {\n      " << program_model.chains.size() << "U,\n      "
     << parts.custom_const_chain_ref << ",\n      " << binding_initializer << "\n    },\n    " << program_initializer
     << "\n  };\n"
     << parts.direct_runs.EmitRoot() << EmitMultiThreadProgramConfig(program_model) << "};\n\n";
  return true;
}

void EmitModelExecutionClass(const DynamicProgramModel &program_model, const ExecutableSourceParts &parts,
                             std::ostringstream &source) {
  const auto cache_count = program_model.chains.size() - program_model.graph_chain_count;
  const char *const base_name = program_model.main_multithread_enabled ? "ProgramBodyMtBase" : "ProgramBodyBase";
  source << "class OM2_PRIVATE Om2DynamicProgramBody : public " << base_name
         << "<Om2DynamicProgramBody, ModelTables> {\n public:\n  using " << base_name
         << "<Om2DynamicProgramBody, ModelTables>::" << base_name << ";\n"
         << parts.bound_support << parts.multithread_support << parts.kernel_impl_support
         << "  aclError RunInitProgram() {\n"
         << (cache_count != 0U ? "    for (size_t i = 0U; i < resolve_caches_.size(); ++i) {\n      chains_[" +
                                     std::to_string(program_model.graph_chain_count) +
                                     "U + i].Set(&resolve_caches_[i], nullptr);\n    }\n"
                               : "")
         << "    OM2_ASSERT_SUCCESS(RunLifecycleKernels(kInitKernelPhase, ModelTables::kOm2Model.program.init));\n    "
            "return kOk;\n "
            " }\n"
         << "  aclError RunMainProgram() {\n"
         << parts.main_kernel_calls << "    return kOk;\n  }\n"
         << "  aclError RunDeInitProgram() {\n"
         << "    OM2_ASSERT_SUCCESS(RunLifecycleKernels(kDeInitKernelPhase, ModelTables::kOm2Model.program.deinit));\n "
            "   return "
            "kOk;\n  }\n"
         << (cache_count != 0U ? "  std::array<ResolveCache, " + std::to_string(cache_count) + "U> resolve_caches_{};\n"
                               : "")
         << "};\n\n";
}

}  // namespace

bool BuildExecutableSource(const DynamicProgramModel &program_model, const ProgramBodyCodegenOption &option,
                           GeneratedProgramSources &sources) {
  ExecutableBindings bindings;
  if (!CollectExecutableBindings(program_model, bindings)) {
    return false;
  }
  RuntimeSourceRequirements requirements;
  ExecutableSourceParts parts;
  if (!PrepareSourceRequirements(program_model, bindings, requirements, parts) ||
      !PrepareExecutionSource(program_model, parts) ||
      !requirements.Finalize(sources, option.source_file_name, program_model.main_multithread_enabled)) {
    return false;
  }
  if (!sources.SetBody(asset_paths::om2_dyn_runtime_internal,
                       EmitDynamicRuntimeInternalHeader(requirements, EmitRunSetup(option), sources)) ||
      !sources.SetBody(asset_paths::om2_dyn_common, EmitDynamicCommonHeader(sources)) ||
      !sources.SetBody(kRuntimeInitHeader, EmitDynamicRuntimeInitHeader(sources, parts.output_initializers)) ||
      !sources.Add("om2_model_api.h", GeneratedFileRole::kHeader, ge::GetOm2ModelApiHeader(),
                   SourceIncludeStage::kModelPreamble) ||
      !sources.Add("om2_model_api_utils.h", GeneratedFileRole::kHeader, ge::GetOm2ModelApiUtilsHeader())) {
    return false;
  }
  if (bindings.has_ge_kernel_bins &&
      (!sources.Add("graph/op_kernel_bin.h", GeneratedFileRole::kHeader, ge::GetOm2KernelBinHeader()) ||
       !sources.Add("graph/host_resource/host_resource.h", GeneratedFileRole::kHeader,
                    ge::GetOm2HostResourceHeader()))) {
    return false;
  }
  std::ostringstream source;
  EmitModelPreamble(program_model, sources, source);
  if (!EmitModelTables(program_model, bindings, parts, source)) {
    return false;
  }
  EmitModelExecutionClass(program_model, parts, source);
  source << "const Plan kModelPlan = Om2DynamicProgramBody::MakePlan(" << parts.output_view << ", "
         << (parts.calibrate_tensor_padding ? "true" : "false") << ");\n}  // namespace om2\n";
  return sources.SetBody(option.source_file_name, source.str());
}

std::string SanitizePathComponent(const std::string &name) {
  std::string sanitized;
  sanitized.reserve(name.size());
  for (const auto c : name) {
    if (std::isalnum(static_cast<uint8_t>(c)) || (c == '_') || (c == '-') || (c == '.')) {
      sanitized.push_back(c);
    } else {
      sanitized.push_back('_');
    }
  }
  return sanitized.empty() || sanitized == "." || sanitized == ".." ? "unknown" : sanitized;
}

void MakeDirIfNeeded(const std::string &path) {
  struct stat stat_buf{};
  if ((stat(path.c_str(), &stat_buf) == 0) && S_ISDIR(stat_buf.st_mode)) {
    return;
  }
  (void)mkdir(path.c_str(), S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH);
}

ge::Status AddGeneratedArtifact(const std::string &file_name, std::string_view content,
                                std::vector<gert::GertModelDataFile> &artifacts) {
  gert::GertModelDataFile artifact;
  artifact.file_name = gert::GertMakeStr(file_name);
  GE_ASSERT_NOTNULL(artifact.file_name);
  artifact.data = gert::GertMakeFileData(content.data(), content.size());
  if (!content.empty()) {
    GE_ASSERT_NOTNULL(artifact.data);
  }
  artifact.data_size = content.size();
  artifacts.push_back(std::move(artifact));
  return ge::SUCCESS;
}

namespace {
bool IsValidArtifactRelativePath(const std::string &relative) {
  if (relative.empty() || relative.front() == '/') {
    return false;
  }
  size_t offset = 0U;
  while (offset <= relative.size()) {
    const auto end = relative.find('/', offset);
    const auto part = relative.substr(offset, end == std::string::npos ? std::string::npos : end - offset);
    if (part.empty() || part == "." || part == "..") {
      return false;
    }
    if (end == std::string::npos) {
      break;
    }
    offset = end + 1U;
  }
  return true;
}

}  // namespace

void DumpGeneratedArtifacts(const std::string &model_name, const std::vector<gert::GertModelDataFile> &artifacts) {
  // The debug dump root can be overridden via environment so multi-rank jobs
  // can direct each rank's diagnostic artifacts to an isolated directory.
  // When unset, the legacy path /tmp/.om2_tmp_workspace is used.
  const char *env_root = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
  const std::string dump_root =
      (env_root != nullptr && env_root[0] != '\0') ? std::string(env_root) : "/tmp/.om2_tmp_workspace";
  MakeDirIfNeeded("/tmp");
  MakeDirIfNeeded(dump_root);
  const std::string dump_dir = dump_root + "/" + SanitizePathComponent(model_name);
  MakeDirIfNeeded(dump_dir);
  for (const auto &artifact : artifacts) {
    const std::string relative = gert::GertGetStr(artifact.file_name);
    if (!IsValidArtifactRelativePath(relative)) {
      continue;
    }
    const std::string file_path = dump_dir + "/" + relative;
    for (auto end = file_path.find('/', dump_dir.size() + 1U); end != std::string::npos;
         end = file_path.find('/', end + 1U)) {
      MakeDirIfNeeded(file_path.substr(0U, end));
    }
    std::ofstream output(file_path, std::ios::out | std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
      continue;
    }
    if (artifact.data_size > 0U) {
      output.write(reinterpret_cast<const char *>(artifact.data.get()),
                   static_cast<std::streamsize>(artifact.data_size));
    }
  }
}

}  // namespace codegen_detail

using namespace codegen_detail;

ge::Status ProgramBodyCodegen::Generate(const ProgramInfo &program_info, const ProgramBodyCodegenOption &option,
                                        ProgramBodyCodegenResult &result) const {
  result = {};
  GE_CHK_BOOL_RET_STATUS(!option.model_name.empty(), ge::FAILED, "[OM2][ProgramBody] model_name is empty");
  GE_CHK_BOOL_RET_STATUS(!option.source_file_name.empty(), ge::FAILED, "[OM2][ProgramBody] source file empty");
  GE_CHK_BOOL_RET_STATUS(!option.makefile_file_name.empty(), ge::FAILED, "[OM2][ProgramBody] makefile file empty");

  const DynamicProgramModel program_model = BuildDynamicProgramModel(program_info, option);
  GE_CHK_BOOL_RET_STATUS(program_model.structured_resources_valid, ge::FAILED,
                         "[OM2][ProgramBody] failed to decode serialized model resources");
  GE_CHK_BOOL_RET_STATUS(program_model.codegen_valid, ge::FAILED,
                         "[OM2][ProgramBody] failed to generate a CodegenImpl kernel");

  GeneratedProgramSources sources;
  GE_CHK_BOOL_RET_STATUS(BuildExecutableSource(program_model, option, sources), ge::FAILED,
                         "[OM2][ProgramBody] failed to expand static execution regions");
  auto makefile = EmitDynamicMakefile(option.model_name, sources);
  GE_ASSERT_TRUE(!makefile.empty());
  makefile.push_back('\n');
  GE_ASSERT_TRUE(
      sources.Add(option.makefile_file_name, GeneratedFileRole::kMakefile, std::move(makefile)) && sources.IsComplete(),
      "[OM2] Failed to emit dynamic runtime sources");
  ProgramBodyCodegenResult local_result;
  for (const auto &file : sources.Files()) {
    GE_ASSERT_SUCCESS(AddGeneratedArtifact(file.path, file.View(), local_result.artifacts));
  }
  DumpGeneratedArtifacts(option.model_name, local_result.artifacts);
  result = std::move(local_result);
  return ge::SUCCESS;
}
}  // namespace om2
}  // namespace gert
