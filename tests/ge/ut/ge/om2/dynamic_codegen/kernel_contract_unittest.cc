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

#include "common/om2/dynamic_codegen/info_collect/special_kernel_rules.h"

namespace gert {
namespace om2 {
namespace {
using Kind = ConstObjectKind;

TEST(Om2KernelContractUT, ShapeAndTilingRulesUseActualPositionsAndSymbolMode) {
  EXPECT_EQ(FindBuiltinConstObjectKind("InferShape", 0U, 4U, 1U), Kind::kStorageShape);
  EXPECT_EQ(FindBuiltinConstObjectKind("InferShape", 0U, 5U, 1U, true), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("InferShape", 1U, 5U, 1U, true), Kind::kTensor);
  EXPECT_EQ(FindBuiltinConstObjectKind("InferShape", 3U, 5U, 1U, true), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("InferShapeRange", 0U, 2U, 3U), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("InferShapeRange", 1U, 2U, 3U), Kind::kProcessPointer);
  for (const auto *type : {"Tiling", "FallibleTiling", "CacheableTiling", "CacheableFallibleTiling"}) {
    SCOPED_TRACE(type);
    EXPECT_EQ(FindBuiltinConstObjectKind(type, 0U, 8U, 1U), Kind::kStorageShape);
    EXPECT_EQ(FindBuiltinConstObjectKind(type, 3U, 8U, 1U), Kind::kProcessPointer);
    EXPECT_EQ(FindBuiltinConstObjectKind(type, 7U, 8U, 1U), Kind::kNone);
  }
  EXPECT_EQ(FindBuiltinConstObjectKind("CacheableTiling", 1U, 8U, 1U, true), Kind::kTensor);
  EXPECT_EQ(FindBuiltinConstObjectKind("CompatibleTiling", 4U, 6U, 1U), Kind::kStorageShape);
}

TEST(Om2KernelContractUT, LaunchObjectPortsExcludeFrameworkAndMixTailInputs) {
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchKernelWithFlag", 9U, 15U, 0U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchKernelWithFlag", 10U, 15U, 0U), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchKernelWithFlag", 11U, 15U, 0U), Kind::kLaunchIo);
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchMixKernelWithHandle", 16U, 21U, 0U), Kind::kLaunchIo);
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchMixKernelWithHandle", 17U, 21U, 0U), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 13U, 16U, 0U), Kind::kTensorData);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 15U, 16U, 0U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchKernelCustom", 13U, 16U, 0U), Kind::kNone);
}

TEST(Om2KernelContractUT, VariableInputContractsFollowTheirRuntimeLayout) {
  EXPECT_EQ(FindBuiltinConstObjectKind("AicpuHostExecFunc", 0U, 5U, 2U), Kind::kStorageShape);
  EXPECT_EQ(FindBuiltinConstObjectKind("AicpuHostExecFunc", 2U, 5U, 2U), Kind::kTensorData);
  EXPECT_EQ(FindBuiltinConstObjectKind("AicpuHostExecFunc", 4U, 5U, 2U), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("CopyFlowLaunch", 5U, 9U, 1U), Kind::kTensorData);
  EXPECT_EQ(FindBuiltinConstObjectKind("CopyFlowLaunch", 6U, 9U, 1U), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("CopyFlowLaunch", 7U, 9U, 1U), Kind::kStorageShape);
  EXPECT_EQ(FindBuiltinConstObjectKind("ExecuteCustomOpWithInferShape", 11U, 12U, 4U), Kind::kTensor);
  EXPECT_EQ(FindBuiltinConstObjectKind("ExecuteCustomOpWithInferShape", 10U, 12U, 4U), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("ExecuteCustomOp", 1U, 11U, 4U), Kind::kTensor);
  EXPECT_EQ(FindBuiltinConstObjectKind("ExecuteCustomOp", 4U, 11U, 4U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("ExecuteHostCustomOpWithInferShape", 4U, 5U, 1U), Kind::kTensor);
  EXPECT_EQ(FindBuiltinConstObjectKind("ExecuteHostCustomOpWithInferShape", 3U, 5U, 1U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("BuildRefTensor", 1U, 3U, 1U), Kind::kTensorData);
  EXPECT_EQ(FindBuiltinConstObjectKind("ExecuteOpLaunch", 1U, 7U, 0U), Kind::kTensor);
}

TEST(Om2KernelContractUT, OnlyValidAtomicV2WorkspaceAcceptsAnEmptyVector) {
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 2U, 14U, 0U), Kind::kTensorDataVector);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 2U, 16U, 0U), Kind::kTensorDataVector);
  EXPECT_NE(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 2U, 13U, 0U), Kind::kTensorDataVector);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 9U, 16U, 0U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 11U, 16U, 0U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 12U, 16U, 0U), Kind::kNone);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelV2", 15U, 16U, 0U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchKernelV2", 2U, 14U, 0U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("LaunchMixKernelV2", 2U, 18U, 0U), Kind::kProcessPointer);
  EXPECT_EQ(FindBuiltinConstObjectKind("AtomicLaunchKernelWithFlag", 3U, 14U, 0U), Kind::kProcessPointer);
}
}  // namespace
}  // namespace om2
}  // namespace gert
