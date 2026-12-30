/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include <type_traits>
#include "common/om2/dynamic_runtime/om2_dyn_runtime_api.h"

namespace {
TEST(KernelDefTest, KeepsReadableMetadataAndNativeCustomIdentity) {
  static_assert(sizeof(::om2::KernelDef) == 64U, "Kernel definitions retain their original layout");
  static_assert(sizeof(::om2::OutputInitAction) == 24U, "Sparse actions contain only consumed fields");
  static_assert(std::is_same<::om2::KernelArrayRef, ::om2::GeneratedArrayRef<::om2::KernelDef>>::value,
                "Kernel arrays use one plain representation");
  ::om2::KernelDef kernel{"registered_name",   "FreeMemory",           {5U, 2U}, {1U, 3U}, ::om2::kNoComputeNode,
                          ::om2::kRunFuncImpl, ::om2::kOutputsCreator, true};
  const ::om2::KernelArrayRef kernels{&kernel, 1U};
  EXPECT_STREQ(kernels[0U].RegistryKey(), "registered_name");
  kernel.is_custom_kernel = false;
  EXPECT_STREQ(kernels[0U].RegistryKey(), "FreeMemory");
  EXPECT_EQ(kernels[0U].inputs.offset, 5U);
  EXPECT_EQ(kernels[0U].outputs.offset, 1U);
  if (sizeof(size_t) > sizeof(uint32_t)) {
    kernel.inputs.offset = static_cast<size_t>(UINT32_MAX) + 1U;
    EXPECT_EQ(kernels[0U].inputs.offset, static_cast<size_t>(UINT32_MAX) + 1U);
  }
}
}  // namespace
