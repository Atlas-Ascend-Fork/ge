/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_COPY_FLOW_H_
#define OM2_KERNEL_COPY_FLOW_H_

namespace om2 {
namespace {
namespace builtin {
static inline aclError InitCopyFlowSizesOutput(gert::Chain &chain, const size_t count) {
  auto storage = gert::ContinuousVector::Create<size_t>(count);
  if (storage == nullptr) {
    return kFailed;
  }
  chain.SetWithDefaultDeleter<uint8_t[]>(storage.release());
  return kOk;
}

#if defined(OM2_RUNTIME_GERT_TENSOR_DATA)
static inline aclError InitCopyFlowTensorOutput(gert::Chain &chain, size_t) {
  auto *value = new (std::nothrow) gert::GertTensorData();
  if (value == nullptr) {
    return kFailed;
  }
  value->SetPlacement(gert::kOnDeviceHbm);
  chain.SetWithDefaultDeleter(value);
  return kOk;
}

static inline aclError InitCopyFlowAllocOutput(gert::Chain &chain, const size_t count) {
  auto storage = gert::ContinuousVector::Create<gert::GertTensorData *>(count);
  if (storage == nullptr) {
    return kFailed;
  }
  auto *values = reinterpret_cast<gert::TypedContinuousVector<gert::GertTensorData *> *>(storage.get());
  auto **data = values->MutableData();
  for (size_t i = 0U; i < count; ++i) {
    data[i] = new (std::nothrow) gert::GertTensorData();
    if (data[i] == nullptr) {
      for (size_t j = 0U; j < i; ++j) {
        delete data[j];
      }
      return kFailed;
    }
  }
  values->SetSize(count);
  chain.Set(storage.release(), [](void *ptr) {
    auto *items = static_cast<gert::TypedContinuousVector<gert::GertTensorData *> *>(ptr);
    for (size_t i = 0U; i < items->GetSize(); ++i) {
      (void)items->MutableData()[i]->Free();
    }
    for (size_t i = 0U; i < items->GetCapacity(); ++i) {
      delete items->MutableData()[i];
    }
    delete[] static_cast<uint8_t *>(ptr);
  });
  return kOk;
}
#endif

}  // namespace builtin
}  // namespace
}  // namespace om2

#endif  // OM2_KERNEL_COPY_FLOW_H_
