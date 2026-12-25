/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_IDENTITY_REF_H_
#define OM2_KERNEL_IDENTITY_REF_H_
namespace om2 {
namespace {
namespace builtin {
template <typename T>
static inline aclError InitHeapChain(gert::Chain &chain) {
  auto *value = new (std::nothrow) T();
  if (value == nullptr) {
    return kFailed;
  }
  chain.SetWithDefaultDeleter(value);
  return kOk;
}
static inline aclError InitLightweightIdentityOutput(gert::Chain &chain, size_t) {
  return InitHeapChain<gert::StorageShape>(chain);
}
#if defined(OM2_RUNTIME_GERT_TENSOR_DATA)
static inline aclError InitRefTensorOutput(gert::Chain &chain, size_t) {
  return InitHeapChain<gert::Tensor>(chain);
}
#endif
}  // namespace builtin

}  // namespace

#if defined(OM2_RUNTIME_BUILD_REF)
OM2_PRIVATE int32_t BuildLightweightRefTensor(const gert::Chain &shape_chain, const gert::Chain &data_chain,
                                              const gert::Chain &attr_chain, gert::Chain &output) {
  const auto *shape = shape_chain.GetPointer<gert::StorageShape>();
  const auto *data = data_chain.GetPointer<gert::GertTensorData>();
  const auto *attr_bytes = attr_chain.GetValue<const void *>();
  auto *tensor = output.GetPointer<gert::Tensor>();
  if (shape == nullptr || data == nullptr || attr_bytes == nullptr || tensor == nullptr) {
    return kFailed;
  }
  // Matches the immutable Const port layout defined by RT2's BuildTensorAttr.
  struct Om2BuildTensorAttrView {
    gert::TensorPlacement placement;
    ge::DataType data_type;
    gert::StorageFormat storage_format;
  };
  Om2BuildTensorAttrView attr{};
  if (memcpy_s(&attr, sizeof(attr), attr_bytes, sizeof(attr)) != EOK) {
    return kFailed;
  }
  tensor->MutableStorageShape() = shape->GetStorageShape();
  tensor->MutableOriginShape() = shape->GetOriginShape();
  tensor->SetDataType(attr.data_type);
  tensor->SetPlacement(attr.placement);
  tensor->MutableFormat() = attr.storage_format;
  tensor->MutableTensorData() = gert::TensorData{data->GetAddr(), nullptr, data->GetSize(), data->GetPlacement()};
  return kOk;
}
#endif

#if defined(OM2_RUNTIME_IDENTITY)
OM2_PRIVATE int32_t CopyLightweightIdentityPairs(const LightweightChainPair *pairs, size_t count) {
  for (const auto &entry : GeneratedArrayRef<LightweightChainPair>{pairs, count}) {
    const auto *input = entry.first->GetPointer<gert::StorageShape>();
    auto *output = entry.second->GetPointer<gert::StorageShape>();
    if (input == nullptr || output == nullptr) {
      return kFailed;
    }
    *output = *input;
  }
  return kOk;
}
#endif
}  // namespace om2
#endif
