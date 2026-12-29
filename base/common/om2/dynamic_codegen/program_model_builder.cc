/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/program_model_builder.h"
#include "om2_dynamic_asset_metadata.h"
#include "common/om2/dynamic_codegen/exec_emitter.h"

#include <algorithm>
#include <limits>
#include <utility>
#include "securec.h"
#include "common/checker.h"
#include "base/runtime/runtime_attrs_def.h"
#include "exe_graph/runtime/compute_node_info.h"
#include "exe_graph/runtime/context_extend.h"
#include "exe_graph/runtime/continuous_buffer.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "framework/runtime/model_desc.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/engine/aicore/resolve_func_handle_kernel_code_builder.h"
#include "common/om2/dynamic_codegen/prepare/compute_node_info_validation.h"

namespace gert {
namespace om2 {
namespace codegen_detail {
namespace {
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

bool DescribeKernelForCodegen(const KernelProgramInfo &kernel, const DynamicProgramModel &model,
                              DynamicKernelCodegenInfo &codegen_info) {
  bool valid = true;
  if (kernel.impl_type == KernelImplType::kCodegenImpl) {
    if (kernel.code_builder == nullptr) {
      valid = false;
    } else {
      auto &desc = codegen_info.description;
      if (kernel.code_builder->DescribeKernel(desc) != ge::GRAPH_SUCCESS || !IsValidKernelDesc(desc)) {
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
}  // namespace

DynamicProgramModel BuildDynamicProgramModel(const ProgramInfo &program_info) {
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
  model.main_fused_groups = AnalyzeFusableGroups(model, program_info.serial_fused_groups);
  CollectFusedMemberKernels(model.main_fused_groups, model, model.main_fused_member_kernels);
  BuildSharedExecPlan(model);
  for (const auto &group : model.main_fused_groups) {
    GELOGI("[OM2][ProgramBody] fused group region=%u steps=[%zu,%zu) chains=%zu group=%s", group.region_index,
           group.step_begin, group.step_end, group.localized_chains.size(), group.group_name.c_str());
  }
  return model;
}
}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
