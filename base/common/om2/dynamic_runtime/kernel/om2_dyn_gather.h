/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_GATHER_H_
#define OM2_KERNEL_GATHER_H_

namespace om2 {
namespace {
namespace builtin {
#if defined(OM2_RUNTIME_GERT_TENSOR_DATA)
static inline aclError InitGatherShapesOutput(gert::Chain &chain, const size_t data_size) {
  if (data_size > std::numeric_limits<size_t>::max() - sizeof(gert::GertTensorData)) {
    return kFailed;
  }
  auto storage = std::make_unique<uint8_t[]>(sizeof(gert::GertTensorData) + data_size);
  // Matches RT2 BuildGatherShapesOutput: inline storage, host placement, stream -1.
  // Its native creator requires a FastNode, unavailable to Load's null-node callback.
  auto *data = new (storage.get()) gert::GertTensorData();
  (void)data->MutableTensorData().SetAddr(storage.get() + sizeof(gert::GertTensorData), nullptr);
  data->SetSize(data_size);
  data->SetPlacement(gert::kOnHost);
  chain.SetWithDefaultDeleter<uint8_t[]>(storage.release());
  return kOk;
}
#endif

}  // namespace builtin
}  // namespace
}  // namespace om2

#endif  // OM2_KERNEL_GATHER_H_
