/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_IDENTITY_H_
#define OM2_KERNEL_IDENTITY_H_

#include <initializer_list>
#include "exe_graph/runtime/kernel_context.h"

namespace om2 {
namespace {
static inline void PointLightweightFromInputs(std::initializer_list<LightweightChainPair> pairs) {
  for (const auto &entry : pairs) {
    entry.second->Set(entry.first->GetValue<void *>(), nullptr);
  }
}

// Point-only has no Shape runtime helper; defer its reference even with -fkeep-inline-functions.
template <typename = void>
static inline aclError CopyLightweightIdentity(std::initializer_list<LightweightChainPair> pairs) {
  return CopyLightweightIdentityPairs(pairs.begin(), pairs.size());
}
}  // namespace
}  // namespace om2
#endif  // OM2_KERNEL_IDENTITY_H_
