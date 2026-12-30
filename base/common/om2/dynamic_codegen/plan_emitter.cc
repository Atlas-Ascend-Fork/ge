/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/plan_emitter.h"
#include "common/om2/dynamic_runtime/om2_dyn_runtime_api.h"

#include <iterator>

#include <limits>
#include <sstream>
#include "common/checker.h"
#include <cstdio>
#include "securec.h"
#include "base/runtime/runtime_attrs_def.h"
#include "exe_graph/runtime/gert_tensor_data.h"

namespace gert {
namespace om2 {
namespace codegen_detail {
namespace {
static_assert(static_cast<uint32_t>(KernelImplType::kEmptyImpl) == ::om2::kEmptyImpl && ::om2::kEmptyImpl == 0U);
static_assert(static_cast<uint32_t>(KernelImplType::kRunFuncImpl) == ::om2::kRunFuncImpl && ::om2::kRunFuncImpl == 1U);
static_assert(static_cast<uint32_t>(KernelImplType::kCodegenImpl) == ::om2::kCodegenImpl && ::om2::kCodegenImpl == 2U);
static_assert(static_cast<uint32_t>(OutputCreatePolicy::kGraphBound) == ::om2::kGraphBound && ::om2::kGraphBound == 0U);
static_assert(static_cast<uint32_t>(OutputCreatePolicy::kOutputsCreator) == ::om2::kOutputsCreator &&
              ::om2::kOutputsCreator == 1U);
static_assert(static_cast<uint32_t>(OutputCreatePolicy::kRuntimeAllocated) == ::om2::kRuntimeAllocated &&
              ::om2::kRuntimeAllocated == 2U);
static_assert(static_cast<uint32_t>(OutputCreatePolicy::kTemporary) == ::om2::kTemporary && ::om2::kTemporary == 3U);
static_assert(static_cast<uint32_t>(OutputCreatePolicy::kCodegenImpl) == ::om2::kCodegenOutput &&
              ::om2::kCodegenOutput == 4U);
static_assert(kInvalidProgramIndex == ::om2::kNoComputeNode);
constexpr const char *kImplNames[] = {"kEmptyImpl", "kRunFuncImpl", "kCodegenImpl"};
constexpr const char *kOutputNames[] = {"kGraphBound", "kOutputsCreator", "kRuntimeAllocated", "kTemporary",
                                        "kCodegenOutput"};
}  // namespace
struct TensorConstPayload {
  uint64_t address;
  uint64_t size;
  int32_t placement;
  int32_t data_type;
  int32_t origin_format;
  int32_t storage_format;
  uint64_t expand_dims_size;
  uint64_t expand_dims_mask;
  uint32_t origin_dim_num;
  uint32_t storage_dim_num;
  int64_t origin_dims[gert::Shape::kMaxDimNum];
  int64_t storage_dims[gert::Shape::kMaxDimNum];
  uint64_t weight_index;
  uint64_t has_weight_index;
  uint64_t weight_data_offset;
  uint64_t weight_data_size;
};

static_assert(sizeof(TensorConstPayload) == 488U, "Tensor const payload layout changed");

std::string EscapeForStringLiteral(const std::string &value) {
  std::string escaped;
  escaped.reserve(value.size() + 8U);
  for (const char c : value) {
    switch (c) {
      case '\\':
      case '"':
        escaped.push_back('\\');
        escaped.push_back(c);
        break;
      case '\n':
        escaped.append("\\n");
        break;
      case '\r':
        escaped.append("\\r");
        break;
      case '\t':
        escaped.append("\\t");
        break;
      default: {
        const auto byte = static_cast<unsigned char>(c);
        if (byte < 0x20U || byte >= 0x7fU) {
          escaped.push_back('\\');
          escaped.push_back(static_cast<char>('0' + ((byte >> 6U) & 7U)));
          escaped.push_back(static_cast<char>('0' + ((byte >> 3U) & 7U)));
          escaped.push_back(static_cast<char>('0' + (byte & 7U)));
        } else {
          escaped.push_back(c);
        }
        break;
      }
    }
  }
  return escaped;
}

std::string EmitWrappedStringLiteral(const std::string &value, const std::string &continuation_indent) {
  constexpr size_t kChunkSize = 80U;
  if (value.empty()) {
    return "\"\"";
  }
  std::ostringstream ss;
  for (size_t offset = 0U; offset < value.size(); offset += kChunkSize) {
    if (offset > 0U) {
      ss << "\n" << continuation_indent;
    }
    ss << "\"" << EscapeForStringLiteral(value.substr(offset, kChunkSize)) << "\"";
  }
  return ss.str();
}

std::string EmitByteValues(const std::vector<uint8_t> &values) {
  std::ostringstream out;
  for (const auto value : values) {
    out << static_cast<uint32_t>(value) << "U, ";
  }
  return out.str();
}

namespace {
std::string EmitComputeNodeTable(const StructuredResourceCodegenInfo &resources, PlanArrays &arrays) {
  const auto emit_anchor_ref = [&arrays](const std::vector<AnchorCodegenInfo> &values) {
    if (values.empty()) {
      return std::string("{nullptr, 0U}");
    }
    std::ostringstream out;
    for (size_t i = 0U; i < values.size(); ++i) {
      out << "{" << values[i].instance_start << "U, " << values[i].instance_num << "U}"
          << (i + 1U == values.size() ? "" : ", ");
    }
    return arrays.LeafRef("GeneratedAnchorDef", out.str(), values.size());
  };
  const auto emit_tensor_ref = [&arrays](const std::vector<TensorDescCodegenInfo> &values) {
    if (values.empty()) {
      return std::string("{nullptr, 0U}");
    }
    std::ostringstream out;
    for (size_t i = 0U; i < values.size(); ++i) {
      const auto &value = values[i];
      out << "{" << value.data_type << ", " << value.origin_format << ", " << value.storage_format << ", "
          << value.expand_dims_size << "U, " << value.expand_dims_mask << "ULL, " << (value.exists ? "true" : "false")
          << "}" << (i + 1U == values.size() ? "" : ", ");
    }
    return arrays.LeafRef("GeneratedTensorDescDef", out.str(), values.size());
  };
  const auto emit_byte_ref = [&arrays](const std::vector<uint8_t> &values) {
    return arrays.LeafRef("uint8_t", EmitByteValues(values), values.size());
  };
  std::ostringstream compute_nodes;
  for (size_t i = 0U; i < resources.compute_node_infos.size(); ++i) {
    const auto &info = resources.compute_node_infos[i];
    compute_nodes << "  {\"" << EscapeForStringLiteral(info.node_name) << "\", \""
                  << EscapeForStringLiteral(info.node_type) << "\", " << emit_byte_ref(info.attrs) << ",\n"
                  << "    " << emit_anchor_ref(info.input_instances) << ", " << emit_anchor_ref(info.output_instances)
                  << ",\n    " << emit_tensor_ref(info.input_descs) << ", " << emit_tensor_ref(info.output_descs)
                  << "},\n";
  }
  return arrays.Ref("GeneratedComputeNodeInfoDef", compute_nodes.str(), resources.compute_node_infos.size());
}

std::string EmitShape(const ShapeCodegenInfo &shape, PlanArrays &arrays) {
  std::ostringstream dims;
  for (const auto dim : shape.dims) {
    dims << dim << "LL, ";
  }
  std::ostringstream out;
  out << "{" << arrays.DeclareLeaf("int64_t", dims.str(), shape.dims.size()) << ", " << shape.dims.size() << "U, ";
  if (shape.dim_num == std::numeric_limits<size_t>::max()) {
    out << "static_cast<size_t>(-1)";
  } else {
    out << shape.dim_num << "U";
  }
  out << "}";
  return out.str();
}

std::string EmitModelIoTables(const ModelDescCodegenInfo &model_desc, const std::vector<uint32_t> &model_input_chains,
                              const std::vector<uint32_t> &model_output_chains, PlanArrays &arrays) {
  std::ostringstream ss;
  const auto emit_io = [&arrays](const ModelIoCodegenInfo &io) {
    std::ostringstream out;
    out << "{\n"
        << "            \"" << EscapeForStringLiteral(io.name) << "\",\n"
        << "            " << io.data_type << ",\n"
        << "            " << io.storage_format << ",\n"
        << "            " << io.origin_format << ",\n"
        << "            " << EmitShape(io.storage_shape, arrays) << ",\n"
        << "            " << EmitShape(io.origin_shape, arrays) << ",\n"
        << "            {" << EmitShape(io.storage_shape_range.min, arrays) << ", "
        << EmitShape(io.storage_shape_range.max, arrays) << "},\n"
        << "            {" << EmitShape(io.origin_shape_range.min, arrays) << ", "
        << EmitShape(io.origin_shape_range.max, arrays) << "},\n"
        << "            " << EmitShape(io.aipp_shape, arrays) << "\n"
        << "          }";
    return out.str();
  };

  const auto emit_io_ref = [&emit_io, &arrays](const std::vector<ModelIoCodegenInfo> &values,
                                               const std::vector<uint32_t> &chain_indices) {
    if (values.empty()) {
      return std::string("{nullptr, 0U}");
    }
    std::ostringstream out;
    for (size_t i = 0U; i < values.size(); ++i) {
      const auto chain_index = i < chain_indices.size() ? chain_indices[i] : kInvalidProgramIndex;
      out << "        {\n          " << emit_io(values[i]) << ",\n          " << chain_index << "U\n        }"
          << (i + 1U == values.size() ? "" : ",") << "\n";
    }
    return arrays.Ref("GeneratedModelIoDef", out.str(), values.size());
  };
  ss << emit_io_ref(model_desc.inputs, model_input_chains) << ",\n        "
     << emit_io_ref(model_desc.outputs, model_output_chains) << "\n      }\n    }";
  return ss.str();
}

}  // namespace

void EmitStructuredResources(const DynamicProgramModel &program_model, const std::vector<uint32_t> &model_input_chains,
                             const std::vector<uint32_t> &model_output_chains, std::string &metadata_initializer,
                             PlanArrays &arrays) {
  const auto &resources = program_model.structured_resources;
  std::ostringstream ss;
  ss << "{\n      " << EmitComputeNodeTable(resources, arrays) << ",\n      {\n        "
     << resources.model_desc.reusable_stream_num << "U,\n        " << resources.model_desc.reusable_event_num
     << "U,\n        " << resources.model_desc.reusable_notify_num << "U,\n        "
     << resources.model_desc.attached_stream_num << "U,\n        ";

  ss << EmitModelIoTables(resources.model_desc, model_input_chains, model_output_chains, arrays);
  metadata_initializer = ss.str();
}

namespace {
std::string EmitGertTensorConstRef(const CustomConstRestoreDescriptor &chain, PlanArrays &arrays) {
  if (chain.payload.size() != sizeof(TensorConstPayload)) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 Tensor chain %u has invalid payload size %zu", chain.chain_index,
           chain.payload.size());
    return {};
  }
  TensorConstPayload def{};
  if (memcpy_s(&def, sizeof(def), chain.payload.data(), sizeof(def)) != EOK) {
    return {};
  }
  if ((def.origin_dim_num > gert::Shape::kMaxDimNum) || (def.storage_dim_num > gert::Shape::kMaxDimNum) ||
      (def.expand_dims_size > gert::ExpandDimsType::kMaxExpandSize)) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 Tensor chain %u has invalid shape fields", chain.chain_index);
    return {};
  }
  int32_t placement = def.placement;
  // kTensorPlacementEnd is the ABI-valid state of a Tensor that owns no data, which is what the
  // collector normalizes an address-less, zero-sized payload to so that op impls see the same
  // state RT2 shows them.  Clamping it to kOnHost here would silently undo that and make impls
  // such as ReshapeInferShapeImpl report an empty tensor, so only clamp genuinely invalid values.
  const bool payload_owns_no_data = (def.address == 0ULL) && (def.size == 0ULL);
  const bool payload_placement_valid =
      ((placement >= static_cast<int32_t>(gert::kOnDeviceHbm)) &&
       (placement < static_cast<int32_t>(gert::kTensorPlacementEnd))) ||
      ((placement == static_cast<int32_t>(gert::kTensorPlacementEnd)) && payload_owns_no_data);
  if (!payload_placement_valid) {
    placement = static_cast<int32_t>(gert::kOnHost);
  }
  // Model-weight Tensor constants are rebound from the host-weight
  // table during Load. Keep the captured address as an initialization
  // fallback for runtime-created tensors that are not host weights.
  std::ostringstream value;
  value << "{" << def.address << "ULL, " << def.size << "ULL, " << placement << ", " << def.data_type << ", "
        << def.origin_format << ", " << def.storage_format << ", " << def.expand_dims_size << "ULL, "
        << def.expand_dims_mask << "ULL, " << def.origin_dim_num << "U, " << def.storage_dim_num << "U, {";
  for (size_t i = 0U; i < def.origin_dim_num; ++i) {
    value << def.origin_dims[i] << (i + 1U == def.origin_dim_num ? "" : ", ");
  }
  value << "}, {";
  for (size_t i = 0U; i < def.storage_dim_num; ++i) {
    value << def.storage_dims[i] << (i + 1U == def.storage_dim_num ? "" : ", ");
  }
  value << "}}";
  return "&InitGertTensorConst, " + arrays.DeclareLeaf("TensorConstDef", value.str(), 1U, /*local=*/true);
}

std::string EmitGertTensorDataConstRef(const CustomConstRestoreDescriptor &chain, PlanArrays &arrays) {
  if (!chain.payload_is_string || chain.payload.empty() || chain.payload.back() != 0U) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 GertTensorData chain %u has invalid payload", chain.chain_index);
    return {};
  }
  unsigned long long address = 0ULL;
  unsigned long long size = 0ULL;
  int placement = 0;
  long long stream_id = 0LL;
  char trailing = '\0';
  const auto *payload = reinterpret_cast<const char *>(chain.payload.data());
  constexpr int kGertTensorDataFieldCount = 4;
  if (sscanf_s(payload, "%llu,%llu,%d,%lld%c", &address, &size, &placement, &stream_id, &trailing,
               static_cast<unsigned int>(sizeof(trailing))) != kGertTensorDataFieldCount) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 GertTensorData chain %u has malformed payload", chain.chain_index);
    return {};
  }
  if ((address > static_cast<unsigned long long>(std::numeric_limits<uintptr_t>::max())) ||
      (size > static_cast<unsigned long long>(std::numeric_limits<size_t>::max())) ||
      (placement < static_cast<int>(gert::kOnDeviceHbm)) ||
      (placement >= static_cast<int>(gert::kTensorPlacementEnd))) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 GertTensorData chain %u has invalid fields", chain.chain_index);
    return {};
  }
  std::ostringstream value;
  value << "{" << address << "ULL, " << size << "ULL, " << placement << "}";
  return "&InitGertTensorDataConst, " + arrays.Declare("TensorDataObjectConstDef", value.str(), 1U);
}

std::string EmitTensorDataObjectConstRef(const CustomConstRestoreDescriptor &chain, PlanArrays &arrays) {
  if (!chain.payload_is_string || chain.payload.empty() || (chain.payload.back() != 0U)) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 TensorData chain %u has invalid payload", chain.chain_index);
    return {};
  }
  unsigned long long address = 0ULL;
  unsigned long long size = 0ULL;
  int placement = 0;
  char trailing = '\0';
  const auto *payload = reinterpret_cast<const char *>(chain.payload.data());
  constexpr int kTensorDataFieldCount = 3;
  if (sscanf_s(payload, "%llu,%llu,%d%c", &address, &size, &placement, &trailing,
               static_cast<unsigned int>(sizeof(trailing))) != kTensorDataFieldCount) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 TensorData chain %u has malformed payload", chain.chain_index);
    return {};
  }
  // Mirror InitTensorDataObjectConst's contract so a bad chain fails here, with its index in
  // the log, instead of surfacing as an opaque kFailed at load time.
  const bool owns_no_data = (address == 0ULL) && (size == 0ULL);
  const bool placement_valid = ((placement >= static_cast<int>(gert::kOnDeviceHbm)) &&
                                (placement < static_cast<int>(gert::kTensorPlacementEnd))) ||
                               ((placement == static_cast<int>(gert::kTensorPlacementEnd)) && owns_no_data);
  if ((address > static_cast<unsigned long long>(std::numeric_limits<uintptr_t>::max())) ||
      (size > static_cast<unsigned long long>(std::numeric_limits<size_t>::max())) || !placement_valid) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 TensorData chain %u has invalid fields: placement=%d size=%llu",
           chain.chain_index, placement, size);
    return {};
  }
  std::ostringstream value;
  value << "{" << address << "ULL, " << size << "ULL, " << placement << "}";
  return "&InitTensorDataObjectConst, " + arrays.Declare("TensorDataObjectConstDef", value.str(), 1U);
}

std::string EmitConstInitializer(const CustomConstRestoreDescriptor &chain, PlanArrays &arrays) {
  if (chain.initializer == "gert_tensor") {
    return EmitGertTensorConstRef(chain, arrays);
  }
  if (chain.initializer == "gert_tensor_data") {
    return EmitGertTensorDataConstRef(chain, arrays);
  }
  if (chain.initializer == "gert_tensor_data_object") {
    return EmitTensorDataObjectConstRef(chain, arrays);
  }
  if (chain.initializer == "model_buffer_data") {
    const auto bytes = arrays.Ref("uint8_t", EmitByteValues(chain.payload), chain.payload.size());
    return "&InitModelBufferDataConst, " + arrays.Declare("GeneratedArrayRef<uint8_t>", bytes, 1U);
  }
  std::string initializer;
  if (chain.initializer == "aicpu_host_proc_func") {
    initializer = "&InitAicpuHostProcFuncConst, ";
  } else if (chain.initializer == "tensor_data_offset") {
    initializer = "&InitTensorDataOffsetConst, ";
  } else if (chain.initializer == "process_local_pointer") {
    initializer = "&InitProcessLocalPointerConst, ";
  } else if (chain.initializer == "null_pointer") {
    initializer = "&InitNullPointerConst, ";
  } else {
    initializer = "&" + chain.initializer + ", ";
  }
  if (chain.payload_is_string) {
    initializer += EmitWrappedStringLiteral(
        std::string(reinterpret_cast<const char *>(chain.payload.data()), chain.payload.size() - 1U), "      ");
  } else {
    initializer += arrays.Declare("uint8_t", EmitByteValues(chain.payload), chain.payload.size());
  }
  return initializer;
}

}  // namespace

std::string EmitCustomConstChainRef(const DynamicProgramModel &program_model, PlanArrays &arrays,
                                    RuntimeSourceRequirements &source_features) {
  std::ostringstream ss;
  for (const auto &chain : program_model.custom_const_chains) {
    source_features.AddConstant(chain.initializer);
    if (chain.initializer.empty() ||
        (chain.payload.empty() && (chain.payload_is_string || chain.initializer != "model_buffer_data")) ||
        (chain.payload_is_string && chain.payload.back() != 0U)) {
      GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 custom const chain %u has invalid initializer payload", chain.chain_index);
      return {};
    }
    const auto initializer = EmitConstInitializer(chain, arrays);
    if (initializer.empty()) {
      return {};
    }
    ss << "    {\n"
       << "      " << chain.chain_index << "U,\n"
       << "      \"" << EscapeForStringLiteral(chain.producer_name) << "\",\n"
       << "      " << initializer << "\n    },\n";
  }
  return arrays.Ref("CustomConstChainDef", ss.str(), program_model.custom_const_chains.size(), /*local=*/true);
}

ge::graphStatus CollectHostTensorBindings(const DynamicProgramModel &program_model,
                                          std::vector<HostTensorBindingCodegenInfo> &bindings) {
  for (const auto &chain : program_model.custom_const_chains) {
    if (chain.initializer != "gert_tensor" || chain.payload.size() != sizeof(TensorConstPayload)) {
      continue;
    }
    TensorConstPayload payload{};
    GE_ASSERT_EOK(memcpy_s(&payload, sizeof(payload), chain.payload.data(), sizeof(payload)));
    if ((payload.has_weight_index != 0U) && (payload.size != 0U)) {
      bindings.push_back({chain.chain_index, static_cast<uint32_t>(payload.weight_index), payload.weight_data_offset,
                          payload.weight_data_size});
    }
  }
  return ge::GRAPH_SUCCESS;
}

std::string EmitIndexRef(const std::vector<uint32_t> &indices, PlanArrays &arrays) {
  std::ostringstream out;
  for (size_t i = 0U; i < indices.size(); ++i) {
    if (indices.size() > 8U) {
      out << (i % 8U == 0U ? "\n  " : " ") << indices[i] << "U,";
    } else {
      out << indices[i] << "U, ";
    }
  }
  if (indices.size() > 8U) {
    out << "\n";
  }
  return arrays.Ref("uint32_t", out.str(), indices.size());
}

bool EmitPortRange(const std::vector<uint32_t> &ports, const size_t chain_count, size_t phase_begin, size_t &port_count,
                   std::ostringstream &ids, std::ostringstream &tables) {
  if (ports.size() > std::numeric_limits<size_t>::max() - port_count) {
    return false;
  }
  tables << "{" << port_count << "U, " << ports.size() << "U}";
  for (const auto &port : ports) {
    if (port >= chain_count) {
      return false;
    }
    ids << ((port_count - phase_begin) % 8U == 0U ? "\n  " : " ") << port << "U,";
    ++port_count;
  }
  return true;
}

bool EmitKernelRecord(const DynamicKernelCodegenInfo &kernel, size_t chain_count, size_t phase_begin,
                      size_t &port_count, std::ostringstream &ids, std::ostringstream &records) {
  records << "  {\"" << EscapeForStringLiteral(kernel.execution_node_name) << "\", \""
          << EscapeForStringLiteral(kernel.kernel_type) << "\", ";
  if (!EmitPortRange(kernel.inputs, chain_count, phase_begin, port_count, ids, records)) {
    return false;
  }
  records << ", ";
  if (!EmitPortRange(kernel.outputs, chain_count, phase_begin, port_count, ids, records)) {
    return false;
  }
  const auto impl = static_cast<uint32_t>(kernel.impl_type);
  const auto policy = static_cast<uint32_t>(kernel.output_policy);
  if (impl >= std::size(kImplNames) || policy >= std::size(kOutputNames)) {
    return false;
  }
  records << ", ";
  if (kernel.compute_node_index == kInvalidProgramIndex) {
    records << "kNoComputeNode";
  } else {
    records << kernel.compute_node_index << "U";
  }
  records << ", " << kImplNames[impl] << ", " << kOutputNames[policy] << ", "
          << (kernel.is_custom_kernel ? "true" : "false") << "},\n";
  return true;
}

bool EmitProgramPhase(const std::vector<DynamicKernelCodegenInfo> &kernels, const char *phase_name, size_t chain_count,
                      size_t &port_count, std::ostringstream &ids, std::ostringstream &program,
                      SharedPlanData &shared) {
  if (kernels.empty()) {
    program << ", {nullptr, 0U}";
    return true;
  }
  ids << "\n  // " << phase_name << " offset " << port_count;
  const auto phase_begin = port_count;
  std::ostringstream records;
  for (const auto &kernel : kernels) {
    if (!EmitKernelRecord(kernel, chain_count, phase_begin, port_count, ids, records)) {
      return false;
    }
  }
  const auto reference = shared.Declare("KernelDef", records.str(), kernels.size());
  program << ", {" << reference << ", " << kernels.size() << "U}";
  return true;
}

std::string EmitPortStorage(const std::string &ids, size_t count, SharedPlanData &shared) {
  if (count == 0U) {
    return "{nullptr, 0U}";
  }
  const auto reference = shared.Declare("uint32_t", ids, count);
  return "{" + reference + ", " + std::to_string(count) + "U}";
}

std::string EmitProgramInitializer(const DynamicProgramModel &model, SharedPlanData &shared) {
  std::ostringstream ids;
  std::ostringstream phases;
  size_t port_count = 0U;
  size_t prefix_count = 0U;
  std::string prefix = "{nullptr, 0U}";
  if (!EmitProgramPhase(model.init, "Init", model.graph_chain_count, port_count, ids, phases, shared)) {
    return {};
  }
  prefix_count = port_count;
  prefix = EmitPortStorage(ids.str(), prefix_count, shared);
  ids.str({});
  ids.clear();
  if (!EmitProgramPhase(model.main, "Main", model.graph_chain_count, port_count, ids, phases, shared) ||
      !EmitProgramPhase(model.deinit, "DeInit", model.graph_chain_count, port_count, ids, phases, shared)) {
    return {};
  }
  const auto ports = EmitPortStorage(ids.str(), port_count - prefix_count, shared);
  return "{" + ports + phases.str() + ", " + prefix + "}";
}

std::string EmitRuntimeBindingInitializer(const RuntimeBindingSources &bindings, PlanArrays &arrays) {
  std::ostringstream ss;
  ss << "{\n"
     << "        " << EmitIndexRef(bindings.stream_chains, arrays) << ",\n"
     << "        " << EmitIndexRef(bindings.external_allocator_chains, arrays) << ",\n"
     << "        " << EmitIndexRef(bindings.model_desc_chains, arrays) << ",\n"
     << "        " << EmitIndexRef(bindings.space_registry_chains, arrays) << ",\n"
     << "        " << EmitIndexRef(bindings.custom_op_registry_chains, arrays) << ",\n";
  if (bindings.binary_bindings.empty()) {
    ss << "        {nullptr, 0U},\n";
  } else {
    std::ostringstream values;
    for (size_t i = 0U; i < bindings.binary_bindings.size(); ++i) {
      values << "    {" << bindings.binary_bindings[i].chain_index << "U, \""
             << EscapeForStringLiteral(bindings.binary_bindings[i].key) << "\", "
             << (bindings.binary_bindings[i].is_ge_kernel_bin ? "true" : "false") << "}"
             << ((i + 1U == bindings.binary_bindings.size()) ? "" : ",") << "\n";
    }
    ss << "        " << arrays.Ref("RuntimeBindingDef::BinaryBinding", values.str(), bindings.binary_bindings.size())
       << ",\n";
  }
  ss << "        " << EmitIndexRef(bindings.outer_weight_mem_chains, arrays) << ",\n";
  if (bindings.host_tensor_bindings.empty()) {
    ss << "        {nullptr, 0U},\n";
  } else {
    std::ostringstream values;
    for (size_t i = 0U; i < bindings.host_tensor_bindings.size(); ++i) {
      const auto &binding = bindings.host_tensor_bindings[i];
      values << "    {" << binding.chain_index << "U, " << binding.weight_index << "U, " << binding.data_offset
             << "ULL, " << binding.data_size << "ULL}" << ((i + 1U == bindings.host_tensor_bindings.size()) ? "" : ",")
             << "\n";
    }
    ss << "        "
       << arrays.Ref("RuntimeBindingDef::HostTensorBinding", values.str(), bindings.host_tensor_bindings.size())
       << ",\n";
  }
  ss << "        " << EmitIndexRef(bindings.session_id_chains, arrays) << ",\n"
     << "        " << EmitIndexRef(bindings.notify_chains, arrays) << ",\n"
     << "        " << EmitIndexRef(bindings.event_chains, arrays) << ",\n"
     << "        " << EmitIndexRef(bindings.rt_session_chains, arrays) << "\n      }";
  return ss.str();
}

std::string EmitExecConstTable(const DynamicProgramModel &model, SharedPlanData &shared) {
  std::ostringstream values;
  values << std::boolalpha;
  for (const auto &entry : model.exec_const_entries) {
    values << "    {" << entry.chain_index << "U, " << entry.blob_offset << "ULL, " << entry.arena_offset << "ULL, "
           << entry.size << "ULL, " << entry.is_string << ", " << entry.is_inline << "},\n";
  }
  std::ostringstream out;
  const auto data = shared.Declare("ExecConstEntryDef", values.str(), model.exec_const_entries.size(), true);
  out << "  inline static constexpr const auto &kExecConstEntries = " << data << ";\n";
  out << "  static constexpr uint64_t kExecConstTotalSize = " << model.exec_const_total_size << "ULL;\n"
      << "  static constexpr uint64_t kExecConstHash = " << model.exec_const_hash << "ULL;\n"
      << "  static constexpr uint64_t kExecConstArenaSize = " << model.exec_const_arena_size << "ULL;\n";
  return out.str();
}

template <typename T>
std::string EmitInputNumbers(const char *type, ::om2::multithread::ArrayView<T> items, PlanArrays &arrays) {
  std::ostringstream values;
  for (size_t i = 0U; i < items.size(); ++i) {
    values << (i % 16U == 0U ? "\n  " : " ") << static_cast<uint32_t>(items[i]) << "U,";
  }
  return arrays.LeafRef(type, values.str(), items.size());
}

std::string EmitInputRoles(::om2::multithread::ArrayView<::om2::multithread::InputRole> roles, PlanArrays &arrays) {
  constexpr const char *names[] = {"kNormal", "kMemory", "kLaunch", "kMemoryExceptAt3"};
  std::ostringstream values;
  for (size_t i = 0U; i < roles.size(); ++i) {
    values << (i % 4U == 0U ? "\n  " : " ") << "multithread::InputRole::" << names[static_cast<size_t>(roles[i])]
           << ",";
  }
  return arrays.LeafRef("::om2::multithread::InputRole", values.str(), roles.size());
}

std::string EmitMultiThreadScheduleDesc(const MultiThreadScheduleDescStorage &storage, PlanArrays &arrays) {
  using namespace ::om2::multithread;
  MultiThreadScheduleDescControl control{};
  const auto view = storage.View(control);
  std::string description = "nullptr";
  if (view.control != nullptr) {
    std::ostringstream ifs, alternatives, groups;
    for (const auto &info : control.ifs) {
      ifs << "{" << info.condition_region << "U," << info.selector_chain << "U," << info.alternative_begin << "U,"
          << info.alternative_count << "U," << info.dispatch_modes << "U},\n";
    }
    for (const auto &branch : control.alternatives) {
      alternatives << "{" << branch.selector_value << "U," << branch.region << "U," << branch.member_begin << "U,"
                   << branch.member_count << "U},\n";
    }
    for (const auto &group : control.groups) {
      groups << "{" << group.edge_end << "U," << static_cast<uint32_t>(group.action) << "U,"
             << static_cast<uint32_t>(group.modes) << "U," << static_cast<uint32_t>(group.source_kind) << "U,"
             << static_cast<uint32_t>(group.target_kind) << "U},\n";
    }
    const auto range = [](Range value) {
      return "{" + std::to_string(value.offset) + "U," + std::to_string(value.count) + "U}";
    };
    const auto values =
        EmitInputNumbers("uint32_t", control.order, arrays) + ",\n" +
        arrays.LeafRef("::om2::multithread::InputIf", ifs.str(), control.ifs.size()) + ",\n" +
        arrays.LeafRef("::om2::multithread::InputAlternative", alternatives.str(), control.alternatives.size()) +
        ",\n" + arrays.LeafRef("::om2::multithread::InputGroup", groups.str(), control.groups.size()) + ",\n" +
        EmitInputNumbers("uint32_t", control.hold, arrays) + ",\n" + std::to_string(control.root_count) + "U," +
        std::to_string(control.common_edge_end) + "U," + range(control.hold_at_three) + "," +
        range(control.hold_after_three);
    description = arrays.DeclareLeaf("::om2::multithread::MultiThreadScheduleDescControl", "{" + values + "}", 1U);
  }
  return "{" + EmitInputRoles(view.roles, arrays) + ",\n" + EmitInputNumbers("uint32_t", view.edges, arrays) + ",\n" +
         description + "," + std::to_string(view.hard_count) + "U," + (view.wide_edges ? "true}" : "false}");
}

std::string EmitLoadOutputInit(const DynamicProgramModel &model, std::string &view, OutputInitializerSlots &slots,
                               const std::string &name) {
  std::ostringstream table;

  size_t count = 0U;
  for (const bool is_main : {false, true}) {
    const auto &kernels = is_main ? model.main : model.init;
    for (size_t index = 0U; index < kernels.size(); ++index) {
      const auto &kernel = kernels[index];
      const auto &spec = kernel.output_init;
      if (kernel.output_policy != OutputCreatePolicy::kCodegenImpl) {
        continue;
      }
      const auto &desc = *spec.initializer;
      if (slots.symbols.size() >= UINT32_MAX) {
        return {};
      }
      const auto inserted =
          slots.symbols.try_emplace(std::string(desc.symbol), static_cast<uint32_t>(slots.symbols.size() + 1U));
      const auto slot = inserted.first->second;
      if (inserted.second) {
        slots.functions += "  &builtin::" + std::string(desc.symbol) + ",\n";
      }
      const bool per_output = desc.per_output;
      table << "  {" << slot << "U, " << (per_output ? "true" : "false") << ", " << spec.chain_index << "U, "
            << spec.argument << "U},\n";
      ++count;
    }
  }
  if (count == 0U) {
    view = "{nullptr, 0U}";
    return {};
  }
  view = "{" + name + ", " + std::to_string(count) + "U}";
  return "const OutputInitAction " + name + "[] = {\n" + table.str() + "};\n";
}

std::string OutputInitializerSlots::Source() const {
  return "using OutputInitFn = aclError (*)(gert::Chain &, size_t);\n"
         "constexpr OutputInitFn kOutputInitializers[] = {\n  nullptr,\n" +
         functions + "};\n";
}
}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
