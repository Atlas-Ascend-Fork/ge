/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef TESTS_GE_UT_OM2_MT_INPUT_TEST_CASES_H_
#define TESTS_GE_UT_OM2_MT_INPUT_TEST_CASES_H_
#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"
#include "common/om2/dynamic_runtime/om2_dyn_runtime_api.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/kernel_tags.h"

namespace gert {
namespace om2 {
namespace {
ProgramBlock LegalInputFixture(ProgramBlock program, const std::vector<ExecTaskType> &roles) {
  std::set<uint32_t> frees;
  for (const auto &edge : program.restored_launch_free_edges) {
    frees.insert(edge.successor);
  }
  for (size_t i = 0U; i < program.kernels.size(); ++i) {
    auto &kernel = program.kernels[i];
    if (!kernel.kernel_type.empty()) {
      continue;
    }
    if (roles[i] == ExecTaskType::LAUNCH) {
      kernel.kernel_type = "LaunchKernelV2";
    } else if (roles[i] == ExecTaskType::MEMORY) {
      kernel.kernel_type = frees.count(i) == 0U ? "AllocMemHbm" : "FreeMemoryHoldAddr";
    } else {
      kernel.kernel_type = "Data";
    }
  }
  for (auto &region : program.regions) {
    for (auto &step : region.steps) {
      if (step.kind == ProgramStepKind::kIf && step.if_info.selector_value_type != Om2ValueType::kUInt32T) {
        step.if_info.selector_chain_index = 0U;
        step.if_info.selector_value_type = Om2ValueType::kUInt32T;
        uint32_t value = 0U;
        for (auto &branch : step.if_info.branches) {
          branch.selector_value = value++;
        }
      }
    }
  }
  return program;
}

std::vector<ExecTaskType> RegisteredInputRoles(const ProgramBlock &program, size_t n) {
  std::vector<ExecTaskType> types;
  for (const auto &kernel : program.kernels) {
    types.push_back(
        ClassifyKernelTask((kernel.is_custom_kernel ? kernel.execution_node_name : kernel.kernel_type).c_str(), n));
  }
  return types;
}

void ExpectInputSchedule(const ProgramBlock &program, const ::om2::multithread::MultiThreadSchedule &schedule,
                         size_t n) {
  MultiThreadProgramPlan expected;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, RegisteredInputRoles(program, n), n, expected));
  const auto source = legacy_rows::EmitRows(LegacyRowModel(program, expected));
  ASSERT_FALSE(source.empty());
  ASSERT_NO_FATAL_FAILURE(ExpectLegacyRows(source, schedule));
  ASSERT_EQ(schedule.worker_types.size(), n);
  EXPECT_EQ(schedule.RequiresSubmissionWait(), expected.RequiresSubmissionWait());
  EXPECT_EQ(schedule.launch_worker_index, expected.launch_worker_index);
  EXPECT_EQ(schedule.removed_launch_free_edges, expected.removed_launch_free_edges);
  EXPECT_EQ(schedule.deferred_branch_free_edges, expected.deferred_branch_free_edges);
  EXPECT_EQ(schedule.hold_overrides, expected.upgraded_hold_addr_free_kernels);
  for (size_t lane = 0U; lane < n; ++lane) {
    EXPECT_EQ(schedule.worker_types[lane], static_cast<uint32_t>(expected.workers[lane].type));
  }
  ASSERT_NO_FATAL_FAILURE(ExpectDispatchLayout(expected, schedule, n));
}

void CompareInputAtEveryN(const ProgramBlock &program) {
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  ::om2::multithread::MultiThreadScheduleDescControl control{};
  const auto input = storage.View(control);
  std::vector<::om2::KernelDef> definitions(program.kernels.size());
  for (size_t i = 0U; i < program.kernels.size(); ++i) {
    definitions[i].impl_type = static_cast<uint32_t>(program.kernels[i].impl_type);
  }
  for (size_t n = 2U; n <= ::om2::multithread::kMaxOm2Workers; ++n) {
    SCOPED_TRACE(n);
    {
      const ::om2::KernelArrayRef main{definitions.data(), definitions.size()};
      ::om2::multithread::MultiThreadSchedule schedule;
      ::om2::multithread::Diagnostic diagnostic;
      ASSERT_EQ(::om2::multithread::BuildMultiThreadSchedule(input, main, n, schedule, diagnostic),
                ::om2::multithread::BuildStatus::kOk)
          << diagnostic.reason;
      ASSERT_NO_FATAL_FAILURE(ExpectInputSchedule(program, schedule, n));
    }
  }
}
}  // namespace

TEST(MtInputTest, MatchesFiveLawfulReferenceFixturesAtEveryNWithPlainKernels) {
  // slow_test_limit = 60000
  const auto fixtures = BuildLegacyRowFixtures();
  for (size_t i = 0U; i < fixtures.size(); ++i) {
    SCOPED_TRACE(i);
    const auto program = LegalInputFixture(fixtures[i].first, fixtures[i].second);
    ASSERT_NO_FATAL_FAILURE(CompareInputAtEveryN(program));
  }
}

TEST(MtInputTest, KeepsEmptyRootDistinctFromIdentityAndSkipsOmittedEmptyIds) {
  auto program = LinearProgram(1U);
  program.kernels[0U].impl_type = KernelImplType::kEmptyImpl;
  program.regions[0U].steps.clear();
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  ::om2::multithread::MultiThreadScheduleDescControl control{};
  const auto input = storage.View(control);
  ASSERT_NE(input.control, nullptr);
  EXPECT_EQ(control.root_count, 0U);
  const ::om2::KernelDef empty{};
  ::om2::multithread::MultiThreadSchedule schedule;
  ::om2::multithread::Diagnostic diagnostic;
  ASSERT_EQ(::om2::multithread::BuildMultiThreadSchedule(input, ::om2::KernelArrayRef{&empty, 1U}, 256U, schedule,
                                                         diagnostic),
            ::om2::multithread::BuildStatus::kOk);
  EXPECT_TRUE(schedule.rows.empty());
  EXPECT_EQ(schedule.worker_offsets.size(), 257U);
  EXPECT_TRUE(schedule.branch_offsets.empty());
}

TEST(MtInputTest, PreservesNonidentityRootOrderAndPureControlEdges) {
  auto program = LinearProgram(5U);
  for (auto &kernel : program.kernels) {
    kernel.kernel_type = "Data";
  }
  program.kernels[2U].impl_type = KernelImplType::kEmptyImpl;
  program.regions[0U].steps = {KernelStep(3U), KernelStep(0U), KernelStep(4U), KernelStep(1U)};
  program.regions[0U].step_control_dependencies = {{0U, 1U}, {1U, 2U}, {2U, 3U}};
  ASSERT_NO_FATAL_FAILURE(CompareInputAtEveryN(program));
}

TEST(MtInputTest, ClassifiesThreeOnlyTensorRolesAndConditionalHoldMasks) {
  // slow_test_limit = 60000
  auto program = LegalInputFixture(DeviceOrderDispatchProgram(), DeviceOrderDispatchTypes());
  for (const auto *type : {"BuildTensor", "BuildTensorStorage", "BuildTensorPureShape"}) {
    program.kernels[1U].kernel_type = type;
    ASSERT_NO_FATAL_FAILURE(CompareInputAtEveryN(program));
  }
}

TEST(MtInputTest, PreservesUnauthorizedRestorationInputs) {
  auto program = LinearProgram(2U);
  program.kernels[0U].kernel_type = "LaunchKernelV2";
  program.kernels[1U].kernel_type = "FreeMemoryHoldAddr";
  program.restored_launch_free_edges = {{0U, 1U}};
  MultiThreadScheduleDescStorage storage;
  program.kernel_dependencies = program.restored_launch_free_edges;
  program.kernels[1U].is_custom_kernel = true;
  program.kernels[1U].execution_node_name = "FreeMemoryHoldAddr";
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  EXPECT_EQ(storage.hard_count, 1U);
  EXPECT_EQ(storage.common_edge_end, 1U);
  ASSERT_EQ(program.restored_launch_free_edges.size(), 1U);
  EXPECT_EQ(program.restored_launch_free_edges[0U].predecessor, 0U);
  EXPECT_EQ(program.restored_launch_free_edges[0U].successor, 1U);
}

TEST(MtInputTest, RejectsInvalidWorkerCountsAtLoad) {
  ::om2::multithread::MultiThreadScheduleDesc input{};
  ::om2::multithread::MultiThreadSchedule schedule;
  ::om2::multithread::Diagnostic diagnostic;
  for (const size_t workers : {1U, 257U}) {
    EXPECT_EQ(::om2::multithread::BuildMultiThreadSchedule(input, {}, workers, schedule, diagnostic),
              ::om2::multithread::BuildStatus::kUnsupported);
    EXPECT_TRUE(schedule.rows.empty());
  }
}
}  // namespace om2
}  // namespace gert

#endif  // TESTS_GE_UT_OM2_MT_INPUT_TEST_CASES_H_
