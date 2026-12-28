/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "const_value_collector.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <limits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "securec.h"
#include "common/checker.h"
#include "common/helper/om2/om2_utils.h"
#include "core/builder/custom_kernel_category.h"
#include "core/builder/node_types.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exec_const_packer.h"
#include "exe_graph/runtime/continuous_vector.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "ge/ge_ir_build.h"
#include "graph/buffer.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/tensor_utils.h"
#include "special_kernel_rules.h"

namespace gert {
namespace om2 {
namespace {
bool HasCustomDataUser(const ge::FastNode &node) {
  for (const auto &edges : node.GetAllOutDataEdgesRef()) {
    for (const auto *const edge : edges) {
      if ((edge != nullptr) && IsCustomKernelNode(edge->dst)) {
        return true;
      }
    }
  }
  return false;
}

ge::graphStatus ParseModelBufferDataConst(const ge::FastNode &node, const ge::Buffer &buffer,
                                          CustomConstRestoreDescriptor &descriptor, const uint32_t chain_index) {
  if (buffer.size() != sizeof(ge::ModelBufferData *)) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "Custom ModelBufferData Const %s has invalid handle size %zu", node.GetNamePtr(),
           buffer.size());
    return ge::GRAPH_PARAM_INVALID;
  }
  ge::ModelBufferData *model_buffer = nullptr;
  GE_ASSERT_EOK(memcpy_s(&model_buffer, sizeof(ge::ModelBufferData *), buffer.data(), sizeof(ge::ModelBufferData *)));
  if (model_buffer == nullptr || model_buffer->length > static_cast<uint64_t>(std::numeric_limits<size_t>::max())) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "Custom ModelBufferData Const %s has invalid buffer metadata", node.GetNamePtr());
    return ge::GRAPH_PARAM_INVALID;
  }
  const size_t length = static_cast<size_t>(model_buffer->length);
  const uint8_t *const data = model_buffer->data.get();
  if (length != 0U && data == nullptr) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "Custom ModelBufferData Const %s has a null buffer with size %zu",
           node.GetNamePtr(), length);
    return ge::GRAPH_PARAM_INVALID;
  }
  descriptor.chain_index = chain_index;
  descriptor.producer_name = node.GetNamePtr();
  descriptor.initializer = "model_buffer_data";
  descriptor.payload_is_string = false;
  if (length != 0U) {
    descriptor.payload.assign(data, data + length);
  }
  return ge::GRAPH_SUCCESS;
}

struct RawTensorData {
  void *address;
  void *manager;
  size_t size;
  gert::TensorPlacement placement;
  uint32_t reserved_0;
  uint8_t reserved_1[40];
};

static_assert(sizeof(RawTensorData) == sizeof(gert::TensorData), "TensorData layout changed");

bool NormalizeTensorDataPlacement(const RawTensorData &data, int32_t &normalized_placement) {
  const bool owns_no_data = (data.address == nullptr) && (data.size == 0U);
  const bool placement_valid =
      ((data.placement >= gert::kOnDeviceHbm) && (data.placement < gert::kTensorPlacementEnd)) ||
      ((data.placement == gert::kTensorPlacementEnd) && owns_no_data);
  // Release() sets kTensorPlacementEnd. Canonicalize data-less snapshots to match
  // the released object and keep the compile cache key stable.
  normalized_placement = static_cast<int32_t>(owns_no_data ? gert::kTensorPlacementEnd : data.placement);
  return placement_valid;
}

ge::graphStatus ParseGertTensorDataConst(const ge::FastNode &node, const ge::Buffer &buffer,
                                         CustomConstRestoreDescriptor &descriptor, const uint32_t chain_index) {
  if (buffer.size() != sizeof(gert::GertTensorData)) {
    return ge::GRAPH_PARAM_INVALID;
  }
  struct RawGertTensorData {
    RawTensorData tensor_data;
    uintptr_t gert_mem_block;
    int64_t stream_id;
  } raw{};
  static_assert(sizeof(RawGertTensorData) == sizeof(gert::GertTensorData), "GertTensorData layout changed");
  GE_ASSERT_EOK(memcpy_s(&raw, sizeof(raw), buffer.data(), sizeof(raw)));
  const auto &data = raw.tensor_data;
  const auto placement = static_cast<int32_t>(data.placement);
  if ((placement < static_cast<int32_t>(gert::kOnDeviceHbm)) ||
      (placement >= static_cast<int32_t>(gert::kTensorPlacementEnd))) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 GertTensorData Const node %s has invalid placement %d", node.GetNamePtr(),
           placement);
    return ge::GRAPH_PARAM_INVALID;
  }
  descriptor.chain_index = chain_index;
  descriptor.producer_name = node.GetNamePtr();
  descriptor.initializer = "gert_tensor_data";
  descriptor.payload_is_string = true;
  const auto payload = std::to_string(reinterpret_cast<uintptr_t>(data.address)) + "," + std::to_string(data.size) +
                       "," + std::to_string(placement) + "," + std::to_string(raw.stream_id);
  descriptor.payload.assign(payload.cbegin(), payload.cend());
  descriptor.payload.push_back(0U);
  return ge::GRAPH_SUCCESS;
}

// A dynamic tiling Const may carry a complete gert::Tensor object.  The object is
// standard-layout, but its TensorData contains a process-local manager callback;
// serialize only the fields needed to reconstruct the same non-owning Tensor.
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

struct RawShape {
  size_t dim_num;
  int64_t dims[gert::Shape::kMaxDimNum];
  uint8_t reserved[40];
};

struct RawStorageShape {
  RawShape origin_shape;
  RawShape storage_shape;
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

struct RawTensor {
  RawStorageShape storage_shape;
  RawStorageFormat storage_format;
  uint8_t version;
  uint8_t reserved[3];
  ge::DataType data_type;
  RawTensorData tensor_data;
  uint8_t reserved_field[40];
};

static_assert(sizeof(RawTensor) == sizeof(gert::Tensor), "Tensor layout changed");

ge::graphStatus ParseTensorConst(const ge::FastNode &node, const ge::Buffer &buffer,
                                 CustomConstRestoreDescriptor &descriptor, const uint32_t chain_index) {
  if (buffer.size() != sizeof(gert::Tensor)) {
    return ge::GRAPH_PARAM_INVALID;
  }
  RawTensor raw{};
  GE_ASSERT_EOK(memcpy_s(&raw, sizeof(raw), buffer.data(), sizeof(raw)));
  if (raw.version != static_cast<uint8_t>(gert::kTensorV1) || raw.tensor_data.manager != nullptr) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 Tensor Const node %s has unsupported version or manager", node.GetNamePtr());
    return ge::GRAPH_PARAM_INVALID;
  }
  int32_t normalized_placement = 0;
  if (!NormalizeTensorDataPlacement(raw.tensor_data, normalized_placement)) {
    GELOGE(ge::GRAPH_PARAM_INVALID,
           "OM2 Tensor Const node %s has invalid TensorData fields: placement=%d address=%p size=%zu",
           node.GetNamePtr(), static_cast<int32_t>(raw.tensor_data.placement), raw.tensor_data.address,
           raw.tensor_data.size);
    return ge::GRAPH_PARAM_INVALID;
  }
  const auto valid_shape = [](const RawShape &shape) { return shape.dim_num <= gert::Shape::kMaxDimNum; };
  if (!valid_shape(raw.storage_shape.origin_shape) || !valid_shape(raw.storage_shape.storage_shape) ||
      (raw.storage_format.expand_dims_type.bits >> gert::ExpandDimsType::kMaxExpandSize) > 0xffU) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 Tensor Const node %s has invalid shape or expand-dims fields",
           node.GetNamePtr());
    return ge::GRAPH_PARAM_INVALID;
  }
  TensorConstPayload payload{};
  payload.address = reinterpret_cast<uintptr_t>(raw.tensor_data.address);
  payload.size = raw.tensor_data.size;
  payload.placement = normalized_placement;
  payload.data_type = static_cast<int32_t>(raw.data_type);
  payload.origin_format = raw.storage_format.origin_format;
  payload.storage_format = raw.storage_format.storage_format;
  payload.expand_dims_size = raw.storage_format.expand_dims_type.bits >> gert::ExpandDimsType::kMaxExpandSize;
  payload.expand_dims_mask = raw.storage_format.expand_dims_type.bits & ((uint64_t{1} << 56U) - 1U);
  payload.origin_dim_num = static_cast<uint32_t>(raw.storage_shape.origin_shape.dim_num);
  payload.storage_dim_num = static_cast<uint32_t>(raw.storage_shape.storage_shape.dim_num);
  std::copy(raw.storage_shape.origin_shape.dims,
            raw.storage_shape.origin_shape.dims + raw.storage_shape.origin_shape.dim_num, payload.origin_dims);
  std::copy(raw.storage_shape.storage_shape.dims,
            raw.storage_shape.storage_shape.dims + raw.storage_shape.storage_shape.dim_num, payload.storage_dims);
  int64_t weight_index = 0;
  const auto op_desc = node.GetOpDescBarePtr();
  bool has_weight_index = false;
  ge::ConstGeTensorPtr weight;
  if (ge::AttrUtils::GetTensor(op_desc, "value", weight) && weight != nullptr) {
    has_weight_index = ge::AttrUtils::GetInt(weight->GetTensorDesc(), "om2_weight_index", weight_index);
  }
  if (!has_weight_index) {
    has_weight_index = ge::AttrUtils::GetInt(op_desc->GetOutputDesc(0U), "om2_weight_index", weight_index);
  }
  if (has_weight_index && weight_index >= 0) {
    payload.weight_index = static_cast<uint64_t>(weight_index);
    payload.has_weight_index = 1U;
    int64_t data_offset = 0;
    if (ge::TensorUtils::GetDataOffset(op_desc->GetOutputDesc(0U), data_offset) == ge::GRAPH_SUCCESS &&
        data_offset >= 0) {
      payload.weight_data_offset = static_cast<uint64_t>(data_offset);
      // The lowering Const descriptor describes the carrier, not the tensor payload.
      payload.weight_data_size = payload.size;
    }
  }
  descriptor.chain_index = chain_index;
  descriptor.producer_name = node.GetNamePtr();
  descriptor.initializer = "gert_tensor";
  descriptor.payload_is_string = false;
  descriptor.payload.resize(sizeof(payload));
  GE_ASSERT_EOK(memcpy_s(descriptor.payload.data(), descriptor.payload.size(), &payload, sizeof(payload)));
  return ge::GRAPH_SUCCESS;
}

// Lowering also stores a bare gert::TensorData inline in a Const node: the 72-byte object itself,
// not the 88-byte GertTensorData wrapper that ParseGertTensorDataConst handles.  As with that
// wrapper, only the non-owning address description may travel through OM2, so serialize the stable
// fields and rebuild the object at load time.
ge::graphStatus ParseTensorDataObjectConst(const ge::FastNode &node, const ge::Buffer &buffer,
                                           CustomConstRestoreDescriptor &descriptor, const uint32_t chain_index) {
  if (buffer.size() != sizeof(gert::TensorData)) {
    return ge::GRAPH_PARAM_INVALID;
  }
  RawTensorData raw{};
  GE_ASSERT_EOK(memcpy_s(&raw, sizeof(raw), buffer.data(), sizeof(raw)));
  // raw.manager is deliberately dropped, exactly as ParseGertTensorDataConst drops it: the manager
  // is a process-local free/share callback and cannot travel through OM2.  The restored object
  // therefore borrows the address without owning it, which matches how consumers use it --
  // UpdateEachArgsInfo only calls GetAddr()/GetSize() -- and keeps Free() from releasing memory
  // this object never owned.
  int32_t normalized_placement = 0;
  if (!NormalizeTensorDataPlacement(raw, normalized_placement)) {
    GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 TensorData Const node %s has invalid placement %d address=%p size=%zu",
           node.GetNamePtr(), static_cast<int32_t>(raw.placement), raw.address, raw.size);
    return ge::GRAPH_PARAM_INVALID;
  }
  descriptor.chain_index = chain_index;
  descriptor.producer_name = node.GetNamePtr();
  descriptor.initializer = "gert_tensor_data_object";
  descriptor.payload_is_string = true;
  const auto payload = std::to_string(reinterpret_cast<uintptr_t>(raw.address)) + "," + std::to_string(raw.size) + "," +
                       std::to_string(normalized_placement);
  descriptor.payload.assign(payload.cbegin(), payload.cend());
  descriptor.payload.push_back(0U);
  return ge::GRAPH_SUCCESS;
}

bool HasWeightMetadata(const ge::FastNode &node) {
  const auto *op = node.GetOpDescBarePtr();
  int64_t index = 0;
  ge::ConstGeTensorPtr weight;
  const auto is_weight = [&index](const ge::GeTensorDesc &desc) {
    return ge::AttrUtils::GetInt(desc, "om2_weight_index", index) || desc.HasAttr(ge::ATTR_NAME_GRAPH_FLATTEN_OFFSET);
  };
  return is_weight(op->GetOutputDesc(0U)) ||
         (ge::AttrUtils::GetTensor(op, "value", weight) && (weight != nullptr) && is_weight(weight->GetTensorDesc()));
}

bool HasType(const std::vector<ConstObjectKind> &consumers, ConstObjectKind kind) {
  return std::find(consumers.cbegin(), consumers.cend(), kind) != consumers.cend();
}

ge::graphStatus NormalizeShape(RawShape &shape) {
  GE_ASSERT_TRUE(shape.dim_num <= gert::Shape::kMaxDimNum);
  std::fill(shape.dims + shape.dim_num, shape.dims + gert::Shape::kMaxDimNum, 0);
  std::fill_n(shape.reserved, sizeof(shape.reserved), 0U);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus RestoreBuiltinConst(BuiltinConstRestorer restorer, const ge::FastNode &consumer,
                                    const ge::Buffer &buffer, CustomConstRestoreDescriptor &descriptor) {
  std::string payload;
  switch (restorer) {
    case BuiltinConstRestorer::kNone:
      return ge::GRAPH_PARAM_INVALID;
    case BuiltinConstRestorer::kDavinciModel: {
      uintptr_t address = 0U;
      GE_ASSERT_TRUE(buffer.size() == sizeof(address));
      GE_ASSERT_EOK(memcpy_s(&address, sizeof(address), buffer.data(), sizeof(address)));
      if (address == 0U) {
        descriptor.initializer = "null_pointer";
        descriptor.payload = {0U};
        return ge::GRAPH_SUCCESS;
      }
      descriptor.initializer = "process_local_pointer";
      payload = std::to_string(address);
      break;
    }
    case BuiltinConstRestorer::kWeightOffset: {
      RawTensorData tensor{};
      GE_ASSERT_TRUE(buffer.size() == sizeof(tensor));
      GE_ASSERT_EOK(memcpy_s(&tensor, sizeof(tensor), buffer.data(), sizeof(tensor)));
      descriptor.initializer = "tensor_data_offset";
      payload = std::to_string(reinterpret_cast<uintptr_t>(tensor.address)) + "," + std::to_string(tensor.size) + "," +
                std::to_string(static_cast<int32_t>(tensor.placement));
      break;
    }
    case BuiltinConstRestorer::kAicpuHostFunction: {
      const auto *type = ge::AttrUtils::GetStr(consumer.GetOpDescBarePtr(), ge::ATTR_NAME_FRAMEWORK_ORIGINAL_TYPE);
      GE_ASSERT_TRUE(type != nullptr && !type->empty(), "OM2 AicpuHostExecFunc %s has no original type",
                     consumer.GetNamePtr());
      descriptor.initializer = "aicpu_host_proc_func";
      payload = *type;
      break;
    }
  }
  descriptor.payload.assign(payload.cbegin(), payload.cend());
  descriptor.payload.push_back(0U);
  return ge::GRAPH_SUCCESS;
}
struct BuiltinConstUse {
  BuiltinConstRestorer restorer;
  const ge::FastNode *consumer;
};
using BuiltinConstUses = std::unordered_map<uint32_t, std::vector<BuiltinConstUse>>;

ge::graphStatus CollectBuiltinConstUses(const std::vector<ge::FastNode *> &nodes, const ChainNormalizer &normalizer,
                                        BuiltinConstUses &uses) {
  for (const auto *node : nodes) {
    GE_ASSERT_NOTNULL(node);
    size_t port = 0U;
    const auto restorer = FindBuiltinConstRestorer(node->GetTypePtr(), node->GetDataInNum(), port);
    if (restorer == BuiltinConstRestorer::kNone) {
      continue;
    }
    if (restorer == BuiltinConstRestorer::kDavinciModel) {
      GE_ASSERT_TRUE(ge::IsOm2OnlineMode(), "OM2 DavinciModelCreate %s is only supported in online mode",
                     node->GetNamePtr());
    }
    std::vector<uint32_t> inputs;
    GE_ASSERT_GRAPH_SUCCESS(normalizer.GetInputChainIndices(*node, inputs));
    GE_ASSERT_TRUE(port < inputs.size());
    const auto chain = inputs[port];
    GE_ASSERT_NOTNULL(normalizer.FindConstProducer(chain), "OM2 kernel %s input %zu has no Const producer",
                      node->GetNamePtr(), port);
    uses[chain].push_back({restorer, node});
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus RestoreBuiltinConstUses(const std::vector<BuiltinConstUse> &uses, const ge::Buffer &buffer,
                                        CustomConstRestoreDescriptor &descriptor) {
  GE_ASSERT_GRAPH_SUCCESS(RestoreBuiltinConst(uses.front().restorer, *uses.front().consumer, buffer, descriptor));
  for (size_t i = 1U; i < uses.size(); ++i) {
    CustomConstRestoreDescriptor candidate;
    GE_ASSERT_GRAPH_SUCCESS(RestoreBuiltinConst(uses[i].restorer, *uses[i].consumer, buffer, candidate));
    GE_ASSERT_TRUE(candidate.initializer == descriptor.initializer && candidate.payload == descriptor.payload,
                   "OM2 custom Const chain %u has inconsistent restore descriptors", descriptor.chain_index);
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ValidateTensorDataVectorConst(const ge::FastNode &node, const ge::Buffer &buffer, bool is_string,
                                              const std::vector<ConstObjectKind> &consumers, bool has_builtin_use) {
  GE_ASSERT_TRUE(!is_string && !has_builtin_use && !HasCustomDataUser(node),
                 "OM2 tensor data vector Const %s has conflicting restoration metadata", node.GetNamePtr());
  GE_ASSERT_TRUE(std::all_of(consumers.cbegin(), consumers.cend(),
                             [](ConstObjectKind kind) { return kind == ConstObjectKind::kTensorDataVector; }),
                 "OM2 tensor data vector Const %s has conflicting consumers", node.GetNamePtr());
  GE_ASSERT_TRUE(buffer.size() == sizeof(ContinuousVector),
                 "OM2 tensor data vector Const %s has %zu bytes, expected %zu bytes for an empty ContinuousVector",
                 node.GetNamePtr(), buffer.size(), sizeof(ContinuousVector));
  ContinuousVector empty{};
  empty.Init(0U);
  GE_ASSERT_TRUE(std::memcmp(buffer.data(), &empty, sizeof(empty)) == 0,
                 "OM2 tensor data vector Const %s is not a canonical empty vector", node.GetNamePtr());
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus CollectSpecialConst(const ge::FastNode &node, const ge::Buffer &buffer, bool is_string,
                                    const std::vector<ConstObjectKind> &consumers, uint32_t chain_index,
                                    CustomConstRestoreDescriptor &descriptor) {
  if (is_string) {
    return ge::GRAPH_SUCCESS;
  }
  if (HasCustomDataUser(node)) {
    return ParseModelBufferDataConst(node, buffer, descriptor, chain_index);
  }
  const bool launch_io = HasType(consumers, ConstObjectKind::kLaunchIo);
  if ((buffer.size() == sizeof(gert::Tensor)) &&
      (launch_io || HasType(consumers, ConstObjectKind::kTensor) ||
       HasType(consumers, ConstObjectKind::kStorageShape) || HasType(consumers, ConstObjectKind::kShape) ||
       HasWeightMetadata(node))) {
    return ParseTensorConst(node, buffer, descriptor, chain_index);
  }
  const bool tensor_data_port = HasType(consumers, ConstObjectKind::kTensorData);
  if ((buffer.size() == sizeof(gert::GertTensorData)) && (tensor_data_port || launch_io)) {
    return ParseGertTensorDataConst(node, buffer, descriptor, chain_index);
  }
  if ((buffer.size() == sizeof(gert::TensorData)) && (tensor_data_port || launch_io)) {
    return ParseTensorDataObjectConst(node, buffer, descriptor, chain_index);
  }
  if ((buffer.size() != 0U) && (HasType(consumers, ConstObjectKind::kProcessPointer) ||
                                HasType(consumers, ConstObjectKind::kTensorDataVector))) {
    GE_ASSERT_TRUE(buffer.size() == sizeof(uintptr_t), "OM2 process-local Const %s has invalid pointer size %zu",
                   node.GetNamePtr(), buffer.size());
    uintptr_t address = 0U;
    GE_ASSERT_EOK(memcpy_s(&address, sizeof(address), buffer.data(), sizeof(address)));
    if (address != 0U) {
      descriptor.chain_index = chain_index;
      descriptor.producer_name = node.GetNamePtr();
      descriptor.initializer = "process_local_pointer";
      const auto payload = std::to_string(address);
      descriptor.payload.assign(payload.cbegin(), payload.cend());
      descriptor.payload.push_back(0U);
    }
  }
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus PackPlainConst(const ge::Buffer &buffer, bool is_string, const std::vector<ConstObjectKind> &consumers,
                               uint32_t chain_index, ExecConstPacker &packer) {
  if (!is_string && (buffer.size() == sizeof(gert::StorageShape)) &&
      (HasType(consumers, ConstObjectKind::kStorageShape) || HasType(consumers, ConstObjectKind::kLaunchIo))) {
    static_assert(sizeof(RawStorageShape) == sizeof(gert::StorageShape), "StorageShape layout changed");
    RawStorageShape shape{};
    GE_ASSERT_EOK(memcpy_s(&shape, sizeof(shape), buffer.data(), sizeof(shape)));
    GE_ASSERT_GRAPH_SUCCESS(NormalizeShape(shape.origin_shape));
    GE_ASSERT_GRAPH_SUCCESS(NormalizeShape(shape.storage_shape));
    std::fill_n(shape.reserved, sizeof(shape.reserved), 0U);
    return packer.Add(chain_index, &shape, sizeof(shape), false);
  }
  if (!is_string && (buffer.size() == sizeof(gert::Shape)) && HasType(consumers, ConstObjectKind::kShape)) {
    static_assert(sizeof(RawShape) == sizeof(gert::Shape), "Shape layout changed");
    RawShape shape{};
    GE_ASSERT_EOK(memcpy_s(&shape, sizeof(shape), buffer.data(), sizeof(shape)));
    GE_ASSERT_GRAPH_SUCCESS(NormalizeShape(shape));
    return packer.Add(chain_index, &shape, sizeof(shape), false);
  }
  return packer.Add(chain_index, buffer.data(), buffer.size(), is_string);
}

using ConstConsumers = std::unordered_map<uint32_t, std::vector<ConstObjectKind>>;

bool RequiresConstObjectKind(Om2ValueType type) {
  switch (type) {
    case Om2ValueType::kGertTensorPtr:
    case Om2ValueType::kGertShapePtr:
    case Om2ValueType::kGertStorageShapePtr:
    case Om2ValueType::kGertTensorDataPtr:
    case Om2ValueType::kGertTensorDataObjectPtr:
    case Om2ValueType::kKernelFuncPtr:
    case Om2ValueType::kFePlatFormInfosPtr:
    case Om2ValueType::kGeOpDescPtr:
    case Om2ValueType::kGertOpImplSpaceRegistryV2Ptr:
    case Om2ValueType::kGertOpImplSpaceRegistryV2ArrayPtr:
    case Om2ValueType::kGeDavinciModelPtr:
    case Om2ValueType::kGertCustomOpRegistryPtr:
    case Om2ValueType::kGertCoreNumInfosPtr:
    case Om2ValueType::kGertTensorDataVectorPtr:
    case Om2ValueType::kGertRtKernelLaunchArgsExPtr:
    case Om2ValueType::kGertTilingFwkDataPtr:
    case Om2ValueType::kGertCacheableTilingFwkDataPtr:
    case Om2ValueType::kAicpuArgsHandlerPtr:
    case Om2ValueType::kGertAicpuExtInfoHandlerPtr:
    case Om2ValueType::kRtSessionPtr:
      return true;
    default:
      return false;
  }
}

ge::graphStatus CollectKernelConstMetadata(const ProgramBlock &block, const std::vector<ChainInfo> &chains,
                                           std::unordered_set<uint32_t> &compile_time, ConstConsumers &consumers) {
  for (const auto &kernel : block.kernels) {
    const auto &folded = kernel.compile_time_const_chain_indices;
    compile_time.insert(folded.cbegin(), folded.cend());
    for (size_t index = 0U; index < kernel.inputs.size(); ++index) {
      const auto &port = kernel.inputs[index];
      GE_ASSERT_TRUE(port.chain_index < chains.size() && chains[port.chain_index].index == port.chain_index,
                     "OM2 kernel %s has invalid input chain %u", kernel.execution_node_name.c_str(), port.chain_index);
      if ((chains[port.chain_index].source_kind == ChainSourceKind::kConstant) &&
          (std::find(folded.cbegin(), folded.cend(), port.chain_index) == folded.cend())) {
        const auto kind =
            index < kernel.const_object_inputs.size() ? kernel.const_object_inputs[index] : ConstObjectKind::kNone;
        if (kind == ConstObjectKind::kNone && kernel.code_builder != nullptr &&
            chains[port.chain_index].binding_phase != ChainBindingPhase::kLoad &&
            RequiresConstObjectKind(port.value_type)) {
          GELOGE(ge::GRAPH_PARAM_INVALID, "OM2 kernel %s Const input %zu (chain %u, type %u) has no object kind",
                 kernel.execution_node_name.c_str(), index, port.chain_index, static_cast<uint32_t>(port.value_type));
          return ge::GRAPH_PARAM_INVALID;
        }
        consumers[port.chain_index].push_back(kind);
      }
    }
  }
  for (const auto &region : block.regions) {
    for (const auto &step : region.steps) {
      if (step.kind == ProgramStepKind::kIf) {
        consumers.try_emplace(step.if_info.selector_chain_index);
      } else if (step.kind == ProgramStepKind::kWhile) {
        consumers.try_emplace(step.while_info.condition_chain_index);
      }
    }
  }
  return ge::GRAPH_SUCCESS;
}
}  // namespace

ge::graphStatus ConstValueCollector::Collect(const ge::ExecuteGraph &execute_graph,
                                             const ChainNormalizer &chain_normalizer, ProgramInfo &program_info) const {
  program_info.custom_const_chains.clear();
  program_info.exec_const_entries.clear();
  program_info.exec_const_blob.clear();
  program_info.exec_const_hash = 0U;
  program_info.exec_const_arena_size = 0U;
  // 1. Gather kernel Const metadata and builtin restoration uses.
  std::unordered_set<uint32_t> compile_time;
  ConstConsumers consumers;
  for (const auto *block : {&program_info.init, &program_info.main, &program_info.deinit}) {
    const auto status = CollectKernelConstMetadata(*block, program_info.chains, compile_time, consumers);
    if (status != ge::GRAPH_SUCCESS) {
      return status;
    }
  }

  const auto nodes = execute_graph.GetAllNodes();
  BuiltinConstUses builtin_uses;
  GE_ASSERT_GRAPH_SUCCESS(CollectBuiltinConstUses(nodes, chain_normalizer, builtin_uses));
  // 2. Restore special Consts and pack the remaining Const bytes.
  ExecConstPacker packer;
  std::unordered_set<uint32_t> collected;
  const std::vector<ConstObjectKind> no_consumers;
  for (const auto *node : nodes) {
    GE_ASSERT_NOTNULL(node);
    if (!IsConstType(node->GetTypePtr()) || (node->GetAllOutDataEdgesSize() == 0U)) {
      continue;
    }
    std::vector<uint32_t> outputs;
    GE_ASSERT_GRAPH_SUCCESS(chain_normalizer.GetOutputChainIndices(*node, outputs));
    GE_ASSERT_TRUE(outputs.size() == 1U && outputs.front() < program_info.chains.size(),
                   "OM2 Const node %s must have one valid output chain", node->GetNamePtr());
    const auto chain = outputs.front();
    const auto users = consumers.find(chain);
    const auto builtin = builtin_uses.find(chain);
    const bool needs_runtime_const = (program_info.chains[chain].binding_phase != ChainBindingPhase::kLoad) &&
                                     ((compile_time.count(chain) == 0U) || (users != consumers.cend()));
    const bool has_builtin_use = builtin != builtin_uses.cend();
    if (!needs_runtime_const && !has_builtin_use) {
      continue;
    }
    GE_ASSERT_TRUE(!needs_runtime_const || collected.insert(chain).second, "OM2 Const chain %u has multiple producers",
                   chain);
    ge::Buffer buffer;
    const auto *op = node->GetOpDescBarePtr();
    GE_ASSERT_TRUE(ge::AttrUtils::GetZeroCopyBytes(op, kConstValue, buffer), "OM2 Const node %s has no value bytes",
                   node->GetNamePtr());
    bool is_string = false;
    (void)ge::AttrUtils::GetBool(op, "is_string", is_string);
    const auto &ports = users == consumers.cend() ? no_consumers : users->second;
    if (HasType(ports, ConstObjectKind::kTensorDataVector) && (buffer.size() != sizeof(uintptr_t))) {
      GE_ASSERT_GRAPH_SUCCESS(ValidateTensorDataVectorConst(*node, buffer, is_string, ports, has_builtin_use));
      GE_ASSERT_GRAPH_SUCCESS(PackPlainConst(buffer, is_string, ports, chain, packer));
      continue;
    }
    CustomConstRestoreDescriptor descriptor;
    // Validate builtin descriptors even when the chain needs no runtime Const.
    if (has_builtin_use) {
      descriptor.chain_index = chain;
      descriptor.producer_name = node->GetNamePtr();
      GE_ASSERT_GRAPH_SUCCESS(RestoreBuiltinConstUses(builtin->second, buffer, descriptor));
    }
    if (!needs_runtime_const) {
      continue;
    }
    if (!has_builtin_use) {
      GE_ASSERT_GRAPH_SUCCESS(CollectSpecialConst(*node, buffer, is_string, ports, chain, descriptor));
    }
    if (!descriptor.initializer.empty()) {
      program_info.custom_const_chains.emplace_back(std::move(descriptor));
    } else {
      GE_ASSERT_GRAPH_SUCCESS(PackPlainConst(buffer, is_string, ports, chain, packer));
    }
  }
  // 3. Finalize the exec_const table and blob.
  return packer.Finalize(program_info);
}
}  // namespace om2
}  // namespace gert
