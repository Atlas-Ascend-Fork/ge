/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdint>
#include <type_traits>

#include "gtest/gtest.h"
#include "om2/model_api/om2_model_api.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "framework/om2/model_data/om2_package_contants.h"
#include "graph/custom_op/args_refresh.h"

namespace {

TEST(Om2AbiEnumCompatibility, ModelExecutionTypeValuesAreFrozen) {
  using ExecutionType = gert::GertModelExecutionType;
  static_assert(std::is_same<std::underlying_type<ExecutionType>::type, uint64_t>::value,
                "Model execution type underlying type changed");
  EXPECT_EQ(static_cast<uint64_t>(ExecutionType::kStatic), 0U);
  EXPECT_EQ(static_cast<uint64_t>(ExecutionType::kDynamic), 1U);
}

TEST(Om2AbiEnumCompatibility, ConstPlacementValuesAreFrozen) {
  using Placement = gert::GertModelDataConstPlacement;
  static_assert(std::is_same<std::underlying_type<Placement>::type, uint64_t>::value,
                "Const placement underlying type changed");
  EXPECT_EQ(static_cast<uint64_t>(Placement::kUnspecified), 0U);
  EXPECT_EQ(static_cast<uint64_t>(Placement::kDevice), 1U);
  EXPECT_EQ(static_cast<uint64_t>(Placement::kHost), 2U);
}

TEST(Om2AbiEnumCompatibility, GertModelArgKindValuesAreFrozen) {
  static_assert(std::is_same<std::underlying_type<GertModelArgKind>::type, uint64_t>::value,
                "GertModelArgKind underlying type changed");
  static_assert(GERT_MODEL_ARG_INPUT == 0U && GERT_MODEL_ARG_OUTPUT == 1U && GERT_MODEL_ARG_WORKSPACE == 2U &&
                    GERT_MODEL_ARG_TILING == 3U && GERT_MODEL_ARG_SHAPE_INFO == 4U &&
                    GERT_MODEL_ARG_LEVEL1_DESC == 5U && GERT_MODEL_ARG_PLACEHOLDER == 6U &&
                    GERT_MODEL_ARG_CUSTOM_VALUE == 7U && GERT_MODEL_ARG_FFTS_ADDR == 8U &&
                    GERT_MODEL_ARG_EVENT_ADDR == 9U && GERT_MODEL_ARG_OVERFLOW_ADDR == 10U &&
                    GERT_MODEL_ARG_EMPTY_ADDR == 11U && GERT_MODEL_ARG_INVALID_KIND == 0xFFFFU,
                "GertModelArgKind value changed");
  EXPECT_EQ(GERT_MODEL_ARG_INPUT, 0U);
  EXPECT_EQ(GERT_MODEL_ARG_OUTPUT, 1U);
  EXPECT_EQ(GERT_MODEL_ARG_WORKSPACE, 2U);
  EXPECT_EQ(GERT_MODEL_ARG_TILING, 3U);
  EXPECT_EQ(GERT_MODEL_ARG_SHAPE_INFO, 4U);
  EXPECT_EQ(GERT_MODEL_ARG_LEVEL1_DESC, 5U);
  EXPECT_EQ(GERT_MODEL_ARG_PLACEHOLDER, 6U);
  EXPECT_EQ(GERT_MODEL_ARG_CUSTOM_VALUE, 7U);
  EXPECT_EQ(GERT_MODEL_ARG_FFTS_ADDR, 8U);
  EXPECT_EQ(GERT_MODEL_ARG_EVENT_ADDR, 9U);
  EXPECT_EQ(GERT_MODEL_ARG_OVERFLOW_ADDR, 10U);
  EXPECT_EQ(GERT_MODEL_ARG_EMPTY_ADDR, 11U);
  EXPECT_EQ(GERT_MODEL_ARG_INVALID_KIND, 0xFFFFU);
}

TEST(Om2AbiEnumCompatibility, SharedLibraryTypeValuesAreFrozen) {
  static_assert(std::is_same<std::underlying_type<GertModelSharedLibraryType>::type, uint64_t>::value,
                "GertModelSharedLibraryType underlying type changed");
  static_assert(GERT_MODEL_SHARED_LIBRARY_SPACE_REGISTRY == 0U && GERT_MODEL_SHARED_LIBRARY_OP_MASTER_DEVICE == 1U &&
                    GERT_MODEL_SHARED_LIBRARY_AUTOFUSE == 2U && GERT_MODEL_SHARED_LIBRARY_CUSTOM_OP == 3U &&
                    GERT_MODEL_SHARED_LIBRARY_UNSPECIFIED == 0xFFFFU,
                "GertModelSharedLibraryType value changed");
  EXPECT_EQ(GERT_MODEL_SHARED_LIBRARY_SPACE_REGISTRY, 0U);
  EXPECT_EQ(GERT_MODEL_SHARED_LIBRARY_OP_MASTER_DEVICE, 1U);
  EXPECT_EQ(GERT_MODEL_SHARED_LIBRARY_AUTOFUSE, 2U);
  EXPECT_EQ(GERT_MODEL_SHARED_LIBRARY_CUSTOM_OP, 3U);
  EXPECT_EQ(GERT_MODEL_SHARED_LIBRARY_UNSPECIFIED, 0xFFFFU);
}

TEST(Om2AbiEnumCompatibility, GertModelTaskLaunchTypeValuesAreFrozen) {
  static_assert(std::is_same<std::underlying_type<GertModelTaskLaunchType>::type, uint64_t>::value,
                "GertModelTaskLaunchType underlying type changed");
  // HCCL 通信下发类型：尾部追加（既有值 0/1/2 冻结，HCCL=3 只增不改）
  static_assert(ACL_RT_LAUNCH_KERNEL_V2 == 0U && RT_STARS_TASK_LAUNCH_WITH_FLAG == 1U &&
                    ACL_RT_LAUNCH_CUSTOM_KERNEL == 2U && ACL_RT_LAUNCH_HCCL == 3U,
                "GertModelTaskLaunchType value changed");
  EXPECT_EQ(ACL_RT_LAUNCH_KERNEL_V2, 0U);
  EXPECT_EQ(RT_STARS_TASK_LAUNCH_WITH_FLAG, 1U);
  EXPECT_EQ(ACL_RT_LAUNCH_CUSTOM_KERNEL, 2U);
  EXPECT_EQ(ACL_RT_LAUNCH_HCCL, 3U);
}

TEST(Om2AbiEnumCompatibility, ExecConstFileTypeIsAppended) {
  static_assert(static_cast<int>(gert::GertFileType::kManifest) == 10, "kManifest value changed");
  static_assert(static_cast<int>(gert::GertFileType::kExecConst) == 11, "kExecConst value changed");
  EXPECT_EQ(static_cast<int>(gert::GertFileType::kExecConst), 11);
}

// 以 int64 序列化在 ATTR_NAME_CUSTOM_TASK_ARGS_MODE 节点属性中并随模型产物持久化，
// 数值为 OM 兼容性保持稳定（见 args_refresh.h 头部约定），只允许尾部追加、不允许重排。
TEST(Om2AbiEnumCompatibility, CustomTaskArgsModeValuesAreFrozen) {
  using Mode = ge::CustomTaskArgsMode;
  static_assert(std::is_same<std::underlying_type<Mode>::type, int64_t>::value,
                "CustomTaskArgsMode underlying type changed");
  EXPECT_EQ(static_cast<int64_t>(Mode::kUnspecified), 0);
  EXPECT_EQ(static_cast<int64_t>(Mode::kNone), 1);
  EXPECT_EQ(static_cast<int64_t>(Mode::kAnnotatedArgs), 2);
  EXPECT_EQ(static_cast<int64_t>(Mode::kUpdateCallback), 3);
}

// pbody 生成代码中的私有枚举 CustomArgsRefreshStrategy 数值锁定与ge::ArgsRefreshStrategy 一致
// kOpDefs 任务表项直接持久化本枚举值（custom_task_code_builder.cc）；
// 改动任一侧数值前必须同步另一侧，并更新 program_generator UT 黄金串。
TEST(Om2AbiEnumCompatibility, ArgsRefreshStrategyValuesAreFrozen) {
  using Strategy = ge::ArgsRefreshStrategy;
  EXPECT_EQ(static_cast<uint64_t>(Strategy::kNone), 0U);
  EXPECT_EQ(static_cast<uint64_t>(Strategy::kAnnotatedArgs), 1U);
  EXPECT_EQ(static_cast<uint64_t>(Strategy::kUpdateCallback), 2U);
}

}  // namespace
