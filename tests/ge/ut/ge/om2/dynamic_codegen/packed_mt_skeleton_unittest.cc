/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include <algorithm>
#include <gtest/gtest.h>
#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"
#include "common/om2/dynamic_runtime/om2_dyn_runtime_api.h"

namespace gert {
namespace om2 {
namespace {
ProgramBlock EdgeInputProgram(uint32_t target = 2U) {
  ProgramBlock program;
  program.root_region_index = 0U;
  program.regions.resize(1U);
  program.kernels.resize(target + 1U);
  for (auto &kernel : program.kernels) {
    kernel.impl_type = KernelImplType::kEmptyImpl;
  }
  for (const uint32_t id : {0U, 1U, target}) {
    program.kernels[id].impl_type = KernelImplType::kRunFuncImpl;
    ProgramStep step;
    step.kernel_index = id;
    program.regions[0U].steps.push_back(step);
  }
  program.kernels[0U].kernel_type = "AllocMemHbm";
  program.kernels[1U].kernel_type = "LaunchKernelV2";
  program.kernels[target].kernel_type = "FreeMemoryHoldAddr";
  program.kernel_dependencies = {{0U, 1U}, {0U, target}, {1U, target}};
  program.restored_launch_free_edges = {{1U, target}};
  return program;
}
}  // namespace

TEST(MtInputEncodingTest, FlatScheduleUsesRoleBytesAndNoControlForEveryWorkerCount) {
  const auto program = EdgeInputProgram();
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  ::om2::multithread::MultiThreadScheduleDescControl control{};
  const auto input = storage.View(control);
  EXPECT_EQ(input.control, nullptr);
  ASSERT_EQ(storage.roles.size(), program.kernels.size());
  EXPECT_EQ(storage.edges.size(), 3U);
  ::om2::KernelDef kernels[3U]{};
  for (auto &kernel : kernels) {
    kernel.impl_type = ::om2::kRunFuncImpl;
  }
  for (size_t workers = 2U; workers <= 256U; ++workers) {
    ::om2::multithread::MultiThreadSchedule schedule;
    ::om2::multithread::Diagnostic diagnostic;
    ASSERT_EQ(::om2::multithread::BuildMultiThreadSchedule(input, {kernels, 3U}, workers, schedule, diagnostic),
              ::om2::multithread::BuildStatus::kOk);
    EXPECT_EQ(schedule.worker_offsets.size(), workers + 1U);
    EXPECT_EQ(schedule.removed_launch_free_edges, 1U);
    EXPECT_TRUE(schedule.dispatches.empty());
  }
}

TEST(MtInputEncodingTest, ExplicitOrderPreservesPermutationAndOmittedEmptyIds) {
  auto program = EdgeInputProgram(3U);
  program.regions[0U].steps = {program.regions[0U].steps[1U], program.regions[0U].steps[0U],
                               program.regions[0U].steps[2U]};
  program.kernel_dependencies = {{1U, 3U}, {0U, 3U}};
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  EXPECT_EQ(storage.order, (std::vector<uint32_t>{1U, 0U, 3U}));
  ::om2::multithread::MultiThreadScheduleDescControl control{};
  EXPECT_NE(storage.View(control).control, nullptr);
}

TEST(MtInputEncodingTest, PreservesRestorationOrderAndDeduplicatesPairs) {
  auto program = EdgeInputProgram(3U);
  program.kernels[2U].impl_type = KernelImplType::kRunFuncImpl;
  program.kernels[2U].kernel_type = "FreeMemoryHoldAddr";
  program.regions[0U].steps.push_back(program.regions[0U].steps.back());
  program.regions[0U].steps[2U].kernel_index = 2U;
  program.kernel_dependencies = {{1U, 2U}, {1U, 3U}, {1U, 2U}};
  program.restored_launch_free_edges = {{1U, 3U}, {1U, 2U}, {1U, 3U}};
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  EXPECT_EQ(storage.hard_count, 0U);
  EXPECT_EQ(storage.edges, (std::vector<uint32_t>{(1U << 16U) | 3U, (1U << 16U) | 2U}));
}

TEST(MtInputEncodingTest, KeepsThirtyTwoBitEndpoints) {
  auto program = EdgeInputProgram(75932U);
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  EXPECT_TRUE(storage.wide_edges);
  EXPECT_EQ(storage.edges, (std::vector<uint32_t>{0U, 1U, 0U, 75932U, 1U, 75932U}));
}

TEST(MtInputEncodingTest, RolesHaveNoDictionaryWidthTransition) {
  auto program = EdgeInputProgram(256U);
  program.regions[0U].steps.clear();
  for (uint32_t i = 0U; i < program.kernels.size(); ++i) {
    program.kernels[i].impl_type = KernelImplType::kRunFuncImpl;
    program.kernels[i].kernel_type = "Data";
    ProgramStep step;
    step.kernel_index = i;
    program.regions[0U].steps.push_back(step);
  }
  program.kernel_dependencies.clear();
  program.restored_launch_free_edges.clear();
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  EXPECT_EQ(storage.roles.size(), program.kernels.size());
  EXPECT_TRUE(std::all_of(storage.roles.begin(), storage.roles.end(), [](::om2::multithread::InputRole role) {
    return role == ::om2::multithread::InputRole::kNormal;
  }));
}

}  // namespace om2
}  // namespace gert
