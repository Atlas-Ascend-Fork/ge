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

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "common/om2/dynamic_codegen/execute_graph_dependencies.h"
#include "common/om2/dynamic_codegen/multithread_program_plan.h"
#include "core/executor/multi_thread_topological/execution_data/free_launch_relation.h"

namespace gert {
namespace om2 {
namespace {
ProgramStep KernelStep(const uint32_t index) {
  ProgramStep step;
  step.kernel_index = index;
  return step;
}

ProgramBlock LinearProgram(const uint32_t kernel_num) {
  ProgramBlock program;
  program.kernels.resize(kernel_num);
  program.regions.resize(1U);
  program.root_region_index = 0U;
  for (uint32_t i = 0U; i < kernel_num; ++i) {
    program.regions[0].steps.push_back(KernelStep(i));
  }
  return program;
}

ProgramBlock IfIslandProgram() {
  auto program = LinearProgram(5U);
  program.plan_type = ProgramPlanType::kStructuredTopological;
  program.regions.resize(4U);
  ProgramStep island;
  island.kind = ProgramStepKind::kIf;
  island.condition_region_index = 1U;
  IfProgramInfo::Branch first;
  first.region_index = 2U;
  IfProgramInfo::Branch second;
  second.region_index = 3U;
  island.if_info.branches = {first, second};
  program.regions[0].steps = {KernelStep(0U), island, KernelStep(4U)};
  program.regions[1].steps = {KernelStep(1U)};
  program.regions[2].steps = {KernelStep(2U)};
  program.regions[3].steps = {KernelStep(3U)};
  return program;
}

ProgramStep AppendDispatchCandidate(ProgramBlock &program, uint32_t first_kernel) {
  ProgramStep step;
  step.kind = ProgramStepKind::kIf;
  step.condition_region_index = static_cast<uint32_t>(program.regions.size());
  step.if_info.selector_chain_index = 42U;
  step.if_info.selector_value_type = Om2ValueType::kUInt32T;
  program.regions.emplace_back();
  program.regions.back().steps = {KernelStep(first_kernel)};
  for (uint32_t branch = 0U; branch < 2U; ++branch) {
    const uint32_t alloc = first_kernel + 1U + 3U * branch;
    IfProgramInfo::Branch info;
    info.selector_value = branch;
    info.region_index = static_cast<uint32_t>(program.regions.size());
    step.if_info.branches.push_back(info);
    program.regions.emplace_back();
    program.regions.back().steps = {KernelStep(alloc), KernelStep(alloc + 1U), KernelStep(alloc + 2U)};
    program.kernel_dependencies.insert(program.kernel_dependencies.end(),
                                       {{alloc, alloc + 1U}, {alloc + 1U, alloc + 2U}});
    program.restored_launch_free_edges.push_back({alloc + 1U, alloc + 2U});
  }
  return step;
}

const std::vector<ExecTaskType> kBranchTypes = {ExecTaskType::NORMAL, ExecTaskType::MEMORY, ExecTaskType::LAUNCH,
                                                ExecTaskType::MEMORY, ExecTaskType::MEMORY, ExecTaskType::LAUNCH,
                                                ExecTaskType::MEMORY};

void ExpectSingleWait(const PlannedExecutionUnit &unit, const size_t worker_index, const uint32_t progress) {
  ASSERT_EQ(unit.waits.size(), 1U);
  EXPECT_EQ(unit.waits[0].worker_index, worker_index);
  EXPECT_EQ(unit.waits[0].progress, progress);
}

ge::FastNode *AddDependencyNode(ge::ExecuteGraph &graph, const char *name) {
  auto desc = std::make_shared<ge::OpDesc>(name, "PlainKernel");
  if ((desc->AddInputDesc(ge::GeTensorDesc()) != ge::GRAPH_SUCCESS) ||
      (desc->AddOutputDesc(ge::GeTensorDesc()) != ge::GRAPH_SUCCESS)) {
    return nullptr;
  }
  return graph.AddNode(desc);
}
ProgramBlock BranchControlledFreeProgram() {
  auto program = LinearProgram(16U);
  program.plan_type = ProgramPlanType::kStructuredTopological;
  const auto first = AppendDispatchCandidate(program, 1U);
  const auto second = AppendDispatchCandidate(program, 8U);
  program.regions[0U].steps = {KernelStep(0U), first, second, KernelStep(15U)};
  program.kernels[0U].kernel_type = "AllocMemHbm";
  program.kernels[0U].outputs = {{8U, Om2ValueType::kGertTensorDataPtr}};
  program.kernels[15U].kernel_type = "FreeMemory";
  program.kernels[15U].inputs = program.kernels[0U].outputs;
  program.regions[0U].step_control_dependencies = {{1U, 3U}};
  return program;
}

std::vector<ExecTaskType> BranchControlledFreeTypes() {
  std::vector<ExecTaskType> types = {ExecTaskType::MEMORY};
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.push_back(ExecTaskType::MEMORY);
  return types;
}

ProgramBlock DeviceOrderDispatchProgram() {
  auto program = BranchControlledFreeProgram();
  program.kernels.resize(20U);
  auto &root = program.regions[0U];
  root.steps.insert(root.steps.begin() + 2, KernelStep(16U));
  root.step_control_dependencies = {{1U, 3U}, {2U, 3U}};
  program.kernels[16U].kernel_type = "LaunchKernelV2";
  for (const uint32_t first : {1U, 8U}) {
    program.kernels[first].kernel_type = "CheckOutputShapesEmpty";
    for (const uint32_t allocation : {first + 1U, first + 4U}) {
      program.kernels[allocation].kernel_type = allocation == 9U ? "AllocBatchHbm" : "AllocMemHbm";
      program.kernels[allocation].outputs = {{100U + allocation, Om2ValueType::kGertTensorDataVectorPtr}};
      program.kernels[allocation + 1U].kernel_type = "LaunchKernelV2";
      auto &free = program.kernels[allocation + 2U];
      free.kernel_type = "FreeBatchHbmHoldAddr";
      free.inputs = program.kernels[allocation].outputs;
    }
  }
  for (const uint32_t tiling : {17U, 18U, 19U}) {
    program.kernels[tiling].kernel_type = "Tiling";
  }
  const auto first_branch = root.steps[1U].if_info.branches[0U].region_index;
  const auto second_branch = root.steps[3U].if_info.branches[0U].region_index;
  auto &first_steps = program.regions[first_branch].steps;
  first_steps.insert(first_steps.begin(), {KernelStep(17U), KernelStep(18U)});
  auto &second_steps = program.regions[second_branch].steps;
  second_steps.insert(second_steps.begin(), KernelStep(19U));
  return program;
}

std::vector<ExecTaskType> DeviceOrderDispatchTypes() {
  auto types = BranchControlledFreeTypes();
  types.insert(types.end(), {ExecTaskType::LAUNCH, ExecTaskType::NORMAL, ExecTaskType::NORMAL, ExecTaskType::NORMAL});
  return types;
}

}  // namespace

TEST(MultithreadProgramPlanTest, SeparatesMemoryLaunchAndRoundRobinNormalWorkers) {
  auto program = LinearProgram(6U);
  const std::vector<ExecTaskType> types = {ExecTaskType::MEMORY, ExecTaskType::LAUNCH, ExecTaskType::NORMAL,
                                           ExecTaskType::NORMAL, ExecTaskType::NORMAL, ExecTaskType::MEMORY};
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 4U, plan));
  ASSERT_EQ(plan.workers.size(), 4U);
  const std::vector<ExecTaskType> expected_types = {ExecTaskType::MEMORY, ExecTaskType::LAUNCH, ExecTaskType::NORMAL,
                                                    ExecTaskType::NORMAL};
  const std::vector<std::vector<uint32_t>> expected_kernels = {{0U, 5U}, {1U}, {2U, 4U}, {3U}};
  for (size_t i = 0U; i < plan.workers.size(); ++i) {
    EXPECT_EQ(plan.workers[i].type, expected_types[i]);
    ASSERT_EQ(plan.workers[i].units.size(), expected_kernels[i].size());
    for (size_t j = 0U; j < expected_kernels[i].size(); ++j) {
      const auto &unit = plan.workers[i].units[j];
      EXPECT_EQ(unit.kind, ExecutionUnitKind::kKernel);
      EXPECT_EQ(unit.kernel_index, expected_kernels[i][j]);
      EXPECT_EQ(unit.root_step_index, expected_kernels[i][j]);
      EXPECT_EQ(unit.progress, j + 1U);
      EXPECT_TRUE(unit.waits.empty());
    }
  }
}

TEST(MultithreadProgramPlanTest, UsesNormalWorkerForLaunchWithTwoThreads) {
  const auto program = LinearProgram(3U);
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, {ExecTaskType::MEMORY, ExecTaskType::LAUNCH, ExecTaskType::NORMAL},
                                          2U, plan));
  ASSERT_EQ(plan.workers.size(), 2U);
  EXPECT_EQ(plan.workers[0].type, ExecTaskType::MEMORY);
  EXPECT_EQ(plan.workers[1].type, ExecTaskType::NORMAL);
  ASSERT_EQ(plan.workers[0].units.size(), 1U);
  ASSERT_EQ(plan.workers[1].units.size(), 2U);
  EXPECT_EQ(plan.workers[0].units[0].kernel_index, 0U);
  EXPECT_EQ(plan.workers[1].units[0].kernel_index, 1U);
  EXPECT_EQ(plan.workers[1].units[1].kernel_index, 2U);
}

TEST(MultithreadProgramPlanTest, CoalescesCrossWorkerWaitsAtLatestPredecessorProgress) {
  auto program = LinearProgram(4U);
  program.kernel_dependencies = {{0U, 1U}, {0U, 2U}, {1U, 2U}, {1U, 2U}, {2U, 3U}};
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(
      program, {ExecTaskType::MEMORY, ExecTaskType::MEMORY, ExecTaskType::LAUNCH, ExecTaskType::NORMAL}, 3U, plan));
  ASSERT_EQ(plan.workers.size(), 3U);
  ASSERT_EQ(plan.workers[0].units.size(), 2U);
  ASSERT_EQ(plan.workers[1].units.size(), 1U);
  ASSERT_EQ(plan.workers[2].units.size(), 1U);
  EXPECT_TRUE(plan.workers[0].units[0].waits.empty());
  EXPECT_TRUE(plan.workers[0].units[1].waits.empty());
  ExpectSingleWait(plan.workers[1].units[0], 0U, 2U);
  ExpectSingleWait(plan.workers[2].units[0], 1U, 1U);
}

TEST(MultithreadProgramPlanTest, KeepsIfIslandAtomicWithCrossWorkerEntryAndExitBarriers) {
  for (const auto type : {ProgramPlanType::kStructuredTopological, ProgramPlanType::kStructuredTopologicalPriority}) {
    auto program = IfIslandProgram();
    program.plan_type = type;
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(
        program,
        {ExecTaskType::MEMORY, ExecTaskType::NORMAL, ExecTaskType::LAUNCH, ExecTaskType::MEMORY, ExecTaskType::LAUNCH},
        3U, plan));
    ASSERT_EQ(plan.workers.size(), 3U);
    ASSERT_EQ(plan.workers[0].units.size(), 1U);
    ASSERT_EQ(plan.workers[1].units.size(), 1U);
    ASSERT_EQ(plan.workers[2].units.size(), 1U);
    const auto &island = plan.workers[2].units[0];
    EXPECT_EQ(island.kind, ExecutionUnitKind::kStructuredIsland);
    EXPECT_EQ(island.kernel_index, kInvalidProgramIndex);
    EXPECT_EQ(island.root_step_index, 1U);
    ExpectSingleWait(island, 0U, 1U);
    EXPECT_EQ(plan.workers[1].units[0].kernel_index, 4U);
    ExpectSingleWait(plan.workers[1].units[0], 2U, 1U);
  }
}

TEST(MultithreadProgramPlanTest, RejectsInvalidPlanInputsAndClearsPreviousPlan) {
  const auto valid = LinearProgram(1U);
  const auto expect_rejected = [&valid](const ProgramBlock &program, const std::vector<ExecTaskType> &types,
                                        const size_t thread_num) {
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(valid, {ExecTaskType::NORMAL}, 3U, plan));
    EXPECT_FALSE(BuildMultiThreadProgramPlan(program, types, thread_num, plan));
    EXPECT_TRUE(plan.workers.empty());
  };
  expect_rejected(valid, {ExecTaskType::NORMAL}, 1U);
  expect_rejected(valid, {}, 3U);
  expect_rejected(valid, {ExecTaskType::MAX}, 3U);
  auto invalid = valid;
  invalid.root_region_index = kInvalidProgramIndex;
  expect_rejected(invalid, {ExecTaskType::NORMAL}, 3U);
  invalid = valid;
  invalid.plan_type = static_cast<ProgramPlanType>(255U);
  expect_rejected(invalid, {ExecTaskType::NORMAL}, 3U);
  invalid = valid;
  invalid.regions[0].steps[0].kernel_index = 1U;
  expect_rejected(invalid, {ExecTaskType::NORMAL}, 3U);
  invalid = valid;
  invalid.regions[0].steps.push_back(KernelStep(0U));
  expect_rejected(invalid, {ExecTaskType::NORMAL}, 3U);
  invalid = valid;
  invalid.regions[0].steps.clear();
  expect_rejected(invalid, {ExecTaskType::NORMAL}, 3U);
}

TEST(MultithreadProgramPlanTest, RejectsReverseAndMissingKernelDependencies) {
  for (const auto dependency : {KernelDependency{1U, 0U}, KernelDependency{0U, 2U}}) {
    auto program = LinearProgram(2U);
    program.kernel_dependencies = {dependency};
    MultiThreadProgramPlan plan;
    EXPECT_FALSE(BuildMultiThreadProgramPlan(program, {ExecTaskType::MEMORY, ExecTaskType::LAUNCH}, 3U, plan));
    EXPECT_TRUE(plan.workers.empty());
  }
}

TEST(MultithreadProgramPlanTest, RejectsUnsupportedAndRecursiveStructuredRegions) {
  for (uint32_t scenario = 0U; scenario < 5U; ++scenario) {
    SCOPED_TRACE(scenario);
    auto program = IfIslandProgram();
    if (scenario == 0U) {
      program.plan_type = ProgramPlanType::kSequential;
    } else if (scenario == 1U) {
      program.regions[0].steps[1].kind = ProgramStepKind::kWhile;
    } else if (scenario == 2U) {
      program.regions[0].steps[1].if_info.branches[0].region_index = 4U;
    } else if (scenario == 3U) {
      program.regions[2].steps = {program.regions[0].steps[1]};
    } else {
      program.regions[3].steps = {KernelStep(2U)};
    }
    MultiThreadProgramPlan plan;
    EXPECT_FALSE(BuildMultiThreadProgramPlan(program, std::vector<ExecTaskType>(5U, ExecTaskType::NORMAL), 3U, plan));
    EXPECT_TRUE(plan.workers.empty());
  }
}

TEST(LaunchFreeDependenciesTest, RestoresDuplicateRelationsOnceAndIsIdempotent) {
  ge::ExecuteGraph graph("restore_dependencies");
  auto *free = AddDependencyNode(graph, "free");
  auto *launch = AddDependencyNode(graph, "launch");
  ASSERT_NE(free, nullptr);
  ASSERT_NE(launch, nullptr);
  ASSERT_TRUE(graph.SetExtAttr(kFreeLaunchRelationsAttr, FreeLaunchRelations{{free, launch}, {free, launch}}));
  ASSERT_EQ(RestoreLaunchFreeDependencies(graph), ge::GRAPH_SUCCESS);
  ASSERT_EQ(free->GetAllInControlEdgesRef().size(), 1U);
  auto *edge = free->GetAllInControlEdgesRef()[0];
  EXPECT_EQ(edge->src, launch);
  EXPECT_EQ(edge->dst, free);
  ASSERT_EQ(RestoreLaunchFreeDependencies(graph), ge::GRAPH_SUCCESS);
  ASSERT_EQ(free->GetAllInControlEdgesRef().size(), 1U);
  EXPECT_EQ(free->GetAllInControlEdgesRef()[0], edge);
  const auto nodes = graph.GetDirectNode();
  ASSERT_EQ(nodes.size(), 2U);
  EXPECT_EQ(nodes[0], launch);
  EXPECT_EQ(nodes[1], free);
}

TEST(LaunchFreeDependenciesTest, PreservesExistingControlOrDataDependency) {
  for (const int32_t port : {ge::kControlEdgeIndex, 0}) {
    ge::ExecuteGraph graph("existing_dependency");
    auto *launch = AddDependencyNode(graph, "launch");
    auto *free = AddDependencyNode(graph, "free");
    auto *edge = graph.AddEdge(launch, port, free, port);
    ASSERT_NE(edge, nullptr);
    ASSERT_TRUE(graph.SetExtAttr(kFreeLaunchRelationsAttr, FreeLaunchRelations{{free, launch}}));
    ASSERT_EQ(RestoreLaunchFreeDependencies(graph), ge::GRAPH_SUCCESS);
    if (port == ge::kControlEdgeIndex) {
      ASSERT_EQ(free->GetAllInControlEdgesRef().size(), 1U);
      EXPECT_EQ(free->GetAllInControlEdgesRef()[0], edge);
    } else {
      EXPECT_TRUE(free->GetAllInControlEdgesRef().empty());
      EXPECT_EQ(free->GetInDataEdgeByIndex(0), edge);
    }
  }
}

TEST(MultithreadProgramPlanTest, UsesRestoredOrderWithoutMakingFreeWaitForLaunch) {
  auto program = LinearProgram(6U);
  // Both launches need work from the MEMORY lane before it can enter the recovery
  // path in kernel 5. The order includes the original edges; the lane waits do not.
  program.kernel_dependencies = {{0U, 1U}, {0U, 2U}, {1U, 3U}, {2U, 3U}, {2U, 4U}, {3U, 5U}};
  program.restored_launch_free_edges = {{1U, 3U}, {2U, 3U}, {2U, 4U}};
  const std::vector<ExecTaskType> types = {ExecTaskType::MEMORY, ExecTaskType::LAUNCH, ExecTaskType::LAUNCH,
                                           ExecTaskType::MEMORY, ExecTaskType::MEMORY, ExecTaskType::MEMORY};
  for (const size_t threads : {2U, 3U}) {
    SCOPED_TRACE(threads);
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, threads, plan));
    EXPECT_EQ(plan.removed_launch_free_edges, 3U);
    ASSERT_EQ(plan.launch_worker_index, 1U);
    ASSERT_EQ(plan.workers[0].units.size(), 4U);
    ASSERT_EQ(plan.workers[1].units.size(), 2U);
    EXPECT_TRUE(plan.workers[0].units[1].waits.empty());
    EXPECT_TRUE(plan.workers[0].units[2].waits.empty());
    EXPECT_EQ(plan.workers[0].units[1].required_launch_progress, 2U);
    EXPECT_EQ(plan.workers[0].units[2].required_launch_progress, 2U);
    EXPECT_EQ(plan.workers[0].units[3].required_launch_progress, 0U);
    EXPECT_TRUE(plan.workers[1].units[0].publishes_launch_progress);
    EXPECT_TRUE(plan.workers[1].units[1].publishes_launch_progress);
    ExpectSingleWait(plan.workers[1].units[0], 0U, 1U);
    EXPECT_TRUE(plan.workers[1].units[1].waits.empty());
  }
}

TEST(MultithreadProgramPlanTest, RetainsDependencyWhenLaunchAndFreeShareAnIsland) {
  auto program = IfIslandProgram();
  program.regions[2U].steps.push_back(KernelStep(3U));
  program.regions[3U].steps.clear();
  program.kernel_dependencies = {{2U, 3U}};
  program.restored_launch_free_edges = {{2U, 3U}};
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(
      program,
      {ExecTaskType::NORMAL, ExecTaskType::NORMAL, ExecTaskType::LAUNCH, ExecTaskType::MEMORY, ExecTaskType::NORMAL},
      3U, plan));
  EXPECT_EQ(plan.removed_launch_free_edges, 0U);
  ASSERT_EQ(plan.workers[2U].units.size(), 3U);
  EXPECT_EQ(plan.workers[2U].units[1U].kind, ExecutionUnitKind::kStructuredIsland);
}

TEST(LaunchFreeDependenciesTest, RejectsForeignOwnersAndInvalidRelationsWithoutAddingEdges) {
  for (uint32_t scenario = 0U; scenario < 5U; ++scenario) {
    SCOPED_TRACE(scenario);
    ge::ExecuteGraph graph("invalid_dependency");
    ge::ExecuteGraph other_graph("other_owner");
    auto *free = AddDependencyNode(graph, "free");
    auto *launch = AddDependencyNode(graph, "launch");
    auto *foreign = AddDependencyNode(other_graph, "foreign");
    const std::vector<FreeLaunchRelation> invalid = {
        {free, foreign}, {foreign, launch}, {nullptr, launch}, {free, nullptr}, {free, free}};
    ASSERT_TRUE(graph.SetExtAttr(kFreeLaunchRelationsAttr, FreeLaunchRelations{invalid[scenario]}));
    EXPECT_NE(RestoreLaunchFreeDependencies(graph), ge::GRAPH_SUCCESS);
    EXPECT_TRUE(free->GetAllInControlEdgesRef().empty());
    EXPECT_TRUE(launch->GetAllOutControlEdgesRef().empty());
    EXPECT_TRUE(foreign->GetAllInControlEdgesRef().empty());
    EXPECT_EQ(graph.GetDirectNodesSize(), 2U);
    EXPECT_EQ(other_graph.GetDirectNodesSize(), 1U);
  }
}
void CheckFlatDispatchBranches(const PlannedBranchDispatch &dispatch, const ProgramStep &branch, size_t threads,
                               uint32_t launch_progress) {
  for (size_t b = 0U; b < dispatch.branches.size(); ++b) {
    const auto &subplan = dispatch.branches[b];
    EXPECT_EQ(subplan.selector_value, b);
    EXPECT_EQ(subplan.region_index, branch.if_info.branches[b].region_index);
    ASSERT_EQ(subplan.workers.size(), threads);
    ASSERT_EQ(subplan.workers[0U].units.size(), 2U + b);
    ASSERT_EQ(subplan.workers[1U].units.size(), 1U);
    const auto &alloc = subplan.workers[0U].units[0U];
    const auto &free = subplan.workers[0U].units[1U];
    const auto &launch = subplan.workers[1U].units[0U];
    EXPECT_EQ(alloc.progress, 2U);
    EXPECT_EQ(free.progress, 3U);
    EXPECT_EQ(free.required_launch_progress, launch_progress);
    EXPECT_TRUE(free.waits.empty());
    EXPECT_EQ(launch.progress, launch_progress);
    EXPECT_TRUE(launch.publishes_launch_progress);
    ExpectSingleWait(launch, 0U, alloc.progress);
  }
}

TEST(MultithreadProgramPlanTest, DispatchesFlatIfWithAbsoluteProgressAndNoImplicitBarriers) {
  auto program = LinearProgram(11U);
  program.plan_type = ProgramPlanType::kStructuredTopologicalPriority;
  const auto branch = AppendDispatchCandidate(program, 1U);
  program.regions[0U].steps = {KernelStep(0U), branch, KernelStep(8U), KernelStep(9U)};
  program.regions[branch.if_info.branches[1U].region_index].steps.push_back(KernelStep(10U));
  std::vector<ExecTaskType> types = {ExecTaskType::MEMORY};
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.insert(types.end(), {ExecTaskType::NORMAL, ExecTaskType::MEMORY, ExecTaskType::MEMORY});

  for (size_t threads : {2U, 3U}) {
    SCOPED_TRACE(threads);
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, threads, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 1U);
    EXPECT_EQ(plan.removed_launch_free_edges, 2U);
    EXPECT_EQ(plan.launch_worker_index, 1U);
    const auto &dispatch = plan.branch_dispatches[0U];
    const size_t selector_lane = threads - 1U;
    const uint32_t launch_progress = threads == 2U ? 2U : 1U;
    const std::vector<uint32_t> exits =
        threads == 2U ? std::vector<uint32_t>{5U, 3U} : std::vector<uint32_t>{5U, 2U, 2U};
    EXPECT_EQ(dispatch.root_step_index, 1U);
    EXPECT_EQ(dispatch.condition_region_index, branch.condition_region_index);
    EXPECT_EQ(dispatch.selector_chain_index, 42U);
    EXPECT_EQ(dispatch.selector_worker_index, selector_lane);
    EXPECT_EQ(dispatch.enter_progress, 1U);
    EXPECT_EQ(dispatch.exit_progress, exits);
    ASSERT_EQ(dispatch.branches.size(), 2U);
    ASSERT_NO_FATAL_FAILURE(CheckFlatDispatchBranches(dispatch, branch, threads, launch_progress));

    ASSERT_EQ(plan.workers.size(), threads);
    for (size_t lane = 0U; lane < threads; ++lane) {
      const size_t dispatch_pos = lane == 0U ? 1U : 0U;
      ASSERT_GT(plan.workers[lane].units.size(), dispatch_pos);
      const auto &unit = plan.workers[lane].units[dispatch_pos];
      EXPECT_EQ(unit.kind, ExecutionUnitKind::kBranchDispatch);
      EXPECT_EQ(unit.dispatch_index, 0U);
      EXPECT_EQ(unit.progress, exits[lane]);
      EXPECT_TRUE(unit.waits.empty());
    }
    const auto &after = plan.workers[selector_lane].units.back();
    EXPECT_EQ(after.kernel_index, 8U);
    EXPECT_EQ(after.progress, exits[selector_lane] + 1U);
    EXPECT_TRUE(after.waits.empty());
    EXPECT_EQ(dispatch.branches[1U].workers[0U].units.back().progress, 4U);
    EXPECT_EQ(plan.workers[0U].units.back().progress, 6U);
  }
}

TEST(MultithreadProgramPlanTest, IgnoresDependenciesBetweenExclusiveBranchesSharingAnOutput) {
  auto program = LinearProgram(7U);
  program.plan_type = ProgramPlanType::kStructuredTopological;
  const auto branch = AppendDispatchCandidate(program, 0U);
  program.regions[0U].steps = {branch};
  program.kernels[1U].outputs.resize(1U);
  program.kernels[4U].outputs.resize(1U);
  program.kernels[5U].inputs.resize(1U);
  program.kernels[1U].outputs[0U].chain_index = 8U;
  program.kernels[4U].outputs[0U].chain_index = 8U;
  program.kernels[5U].inputs[0U].chain_index = 8U;
  program.kernel_dependencies.emplace_back(KernelDependency{1U, 5U});
  // This false edge points backwards across alternatives in the flattened input.
  program.kernel_dependencies.emplace_back(KernelDependency{6U, 2U});

  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, kBranchTypes, 3U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 1U);
  const auto &branches = plan.branch_dispatches[0U].branches;
  ASSERT_EQ(branches.size(), 2U);
  for (size_t b = 0U; b < branches.size(); ++b) {
    ASSERT_EQ(branches[b].workers[1U].units.size(), 1U);
    const auto &launch = branches[b].workers[1U].units[0U];
    EXPECT_EQ(launch.kernel_index, 2U + 3U * b);
    ExpectSingleWait(launch, 0U, 1U);
  }
}

void ConfigureFallbackScenario(uint32_t scenario, ProgramBlock &program, ProgramStep &first,
                               std::vector<ExecTaskType> &types) {
  switch (scenario) {
    case 0U: {
      auto &outer_steps = program.regions[first.if_info.branches[0U].region_index].steps;
      auto inner_steps = std::move(outer_steps);
      ProgramStep nested;
      nested.kind = ProgramStepKind::kIf;
      IfProgramInfo::Branch inner;
      inner.region_index = static_cast<uint32_t>(program.regions.size());
      nested.if_info.branches.push_back(inner);
      outer_steps = {nested};
      program.regions.emplace_back();
      program.regions.back().steps = std::move(inner_steps);
      break;
    }
    case 1U:
      program.restored_launch_free_edges.erase(program.restored_launch_free_edges.begin(),
                                               program.restored_launch_free_edges.begin() + 2);
      break;
    case 2U:
      types[0U] = ExecTaskType::MEMORY;
      break;
    case 3U:
      program.kernel_dependencies.push_back({3U, 1U});
      break;
    case 4U:
      first.if_info.selector_value_type = Om2ValueType::kUnknown;
      break;
    case 5U:
      first.if_info.branches[1U].selector_value = first.if_info.branches[0U].selector_value;
      break;
    default:
      first.if_info.has_inner_data_control_edges = true;
      break;
  }
}

TEST(MultithreadProgramPlanTest, FallsBackLocallyWhenAnIfCannotBeDispatched) {
  for (uint32_t scenario = 0U; scenario < 7U; ++scenario) {
    SCOPED_TRACE(scenario);
    auto program = LinearProgram(15U);
    program.plan_type = ProgramPlanType::kStructuredTopological;
    auto first = AppendDispatchCandidate(program, 0U);
    const auto second = AppendDispatchCandidate(program, 7U);
    auto types = kBranchTypes;
    types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
    types.push_back(ExecTaskType::MEMORY);
    ConfigureFallbackScenario(scenario, program, first, types);
    program.regions[0U].steps = {first, second, KernelStep(14U)};

    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 1U);
    EXPECT_EQ(plan.removed_launch_free_edges, 2U);
    EXPECT_EQ(plan.branch_dispatches[0U].root_step_index, 1U);
    EXPECT_EQ(plan.branch_dispatches[0U].enter_progress, 2U);
    const auto &selector = plan.workers[2U].units;
    ASSERT_EQ(selector.size(), 2U);
    EXPECT_EQ(selector[0U].kind, ExecutionUnitKind::kStructuredIsland);
    EXPECT_EQ(selector[0U].progress, 1U);
    EXPECT_EQ(selector[1U].kind, ExecutionUnitKind::kBranchDispatch);
    EXPECT_EQ(plan.workers[0U].units.back().kernel_index, 14U);
    EXPECT_EQ(plan.workers[0U].units.back().progress, 4U);
  }
}

TEST(MultithreadProgramPlanTest, CombinesRootAndConsecutiveBranchDispatchRelations) {
  auto program = LinearProgram(17U);
  program.plan_type = ProgramPlanType::kStructuredTopological;
  const auto first = AppendDispatchCandidate(program, 2U);
  const auto second = AppendDispatchCandidate(program, 9U);
  program.regions[0U].steps = {KernelStep(0U), KernelStep(1U), first, second, KernelStep(16U)};
  program.restored_launch_free_edges.push_back({0U, 1U});
  program.kernel_dependencies.push_back({0U, 1U});
  program.regions[0U].step_control_dependencies = {{0U, 1U}, {0U, 2U}, {2U, 3U}, {3U, 4U}};
  std::vector<ExecTaskType> types = {ExecTaskType::LAUNCH, ExecTaskType::MEMORY};
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.push_back(ExecTaskType::NORMAL);

  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 2U);
  EXPECT_EQ(plan.removed_launch_free_edges, 5U);
  EXPECT_EQ(plan.workers[0U].units[0U].required_launch_progress, 1U);
  EXPECT_TRUE(plan.workers[0U].units[0U].waits.empty());
  EXPECT_TRUE(plan.workers[1U].units[0U].publishes_launch_progress);
  EXPECT_EQ(plan.branch_dispatches[0U].exit_progress, (std::vector<uint32_t>{4U, 3U, 2U}));
  EXPECT_EQ(plan.branch_dispatches[1U].exit_progress, (std::vector<uint32_t>{7U, 5U, 4U}));
  EXPECT_EQ(plan.branch_dispatches[1U].enter_progress, 3U);
  const auto &units = plan.workers[2U].units;
  ASSERT_EQ(units.size(), 3U);
  EXPECT_EQ(units[0U].dispatch_index, 0U);
  EXPECT_EQ(units[1U].dispatch_index, 1U);
  ExpectSingleWait(units[0U], 1U, 1U);
  ASSERT_EQ(units[1U].waits.size(), 2U);
  EXPECT_EQ(units[1U].waits[0U].progress, 4U);
  EXPECT_EQ(units[1U].waits[1U].progress, 3U);
  EXPECT_EQ(units[2U].progress, 5U);
  ASSERT_EQ(units[2U].waits.size(), 2U);
  EXPECT_EQ(units[2U].waits[0U].progress, 7U);
  EXPECT_EQ(units[2U].waits[1U].progress, 5U);
  for (size_t lane : {0U, 1U}) {
    for (const auto &unit : plan.workers[lane].units) {
      if (unit.kind == ExecutionUnitKind::kBranchDispatch) {
        EXPECT_TRUE(unit.waits.empty());
      }
    }
  }
}
TEST(MultithreadProgramPlanTest, RoutesDataWaitsToTheConsumingKernelAndTheProducingLane) {
  auto program = LinearProgram(20U);
  program.plan_type = ProgramPlanType::kStructuredTopological;
  const auto first = AppendDispatchCandidate(program, 2U);
  const auto second = AppendDispatchCandidate(program, 9U);
  program.regions[0U].steps = {KernelStep(0U),  KernelStep(1U), first,          KernelStep(16U),
                               KernelStep(17U), second,         KernelStep(18U)};
  std::vector<ExecTaskType> types = {ExecTaskType::MEMORY, ExecTaskType::LAUNCH};
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.insert(types.end(), {ExecTaskType::NORMAL, ExecTaskType::NORMAL, ExecTaskType::MEMORY, ExecTaskType::NORMAL});
  program.regions[second.if_info.branches[0U].region_index].steps.push_back(KernelStep(19U));
  program.kernels[3U].outputs.resize(1U);
  program.kernels[7U].outputs.resize(1U);
  program.kernels[3U].outputs[0U].chain_index = 8U;
  program.kernels[7U].outputs[0U].chain_index = 8U;
  program.kernels[17U].inputs.resize(1U);
  program.kernels[17U].inputs[0U].chain_index = 8U;
  program.kernel_dependencies.insert(
      program.kernel_dependencies.end(),
      {{0U, 2U}, {1U, 3U}, {2U, 3U}, {3U, 16U}, {3U, 17U}, {7U, 17U}, {5U, 9U}, {2U, 18U}, {5U, 10U}, {5U, 19U}});
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 2U);
  const auto &a = plan.branch_dispatches[0U];
  const auto &b = plan.branch_dispatches[1U];
  const auto &normal = plan.workers[2U].units;
  ASSERT_EQ(normal.size(), 4U);
  ExpectSingleWait(normal[0U], 0U, 1U);
  ExpectSingleWait(a.branches[0U].workers[0U].units[0U], 1U, 1U);
  ExpectSingleWait(normal[1U], 0U, a.exit_progress[0U]);
  // The MEMORY producer was already observed by the preceding NORMAL kernel.
  ExpectSingleWait(normal[2U], 1U, a.exit_progress[1U]);
  EXPECT_TRUE(normal[3U].waits.empty());
  EXPECT_TRUE(b.branches[0U].workers[0U].units[0U].waits.empty());
  EXPECT_TRUE(b.branches[0U].workers[2U].units[0U].waits.empty());
  // Entering b on MEMORY also observed the earlier NORMAL progress of a.
  EXPECT_TRUE(plan.workers[0U].units.back().waits.empty());

  program.kernel_dependencies.push_back({9U, 3U});
  EXPECT_FALSE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
}

TEST(MultithreadProgramPlanTest, WaitsForAnExternalSelectorProducerOnAnotherNormalLane) {
  auto program = LinearProgram(10U);
  program.plan_type = ProgramPlanType::kStructuredTopological;
  auto branch = AppendDispatchCandidate(program, 2U);
  program.regions[branch.condition_region_index].steps.clear();
  program.kernels[2U].impl_type = KernelImplType::kEmptyImpl;
  program.regions[0U].steps = {KernelStep(0U), KernelStep(1U), branch, KernelStep(9U)};
  program.regions[0U].step_control_dependencies = {{2U, 3U}};
  program.kernels[1U].outputs.resize(1U);
  program.kernels[1U].outputs[0U].chain_index = branch.if_info.selector_chain_index;
  std::vector<ExecTaskType> types = {ExecTaskType::NORMAL, ExecTaskType::NORMAL};
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  types.push_back(ExecTaskType::MEMORY);
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 4U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 1U);
  ExpectSingleWait(plan.workers[2U].units.back(), 3U, 1U);
  EXPECT_TRUE(plan.workers[3U].units.back().waits.empty());
  const auto &exits = plan.branch_dispatches[0U].exit_progress;
  const auto &controlled = plan.workers[0U].units.back();
  ASSERT_EQ(controlled.waits.size(), 2U);
  EXPECT_EQ(controlled.waits[0U].worker_index, 1U);
  EXPECT_EQ(controlled.waits[0U].progress, exits[1U]);
  EXPECT_EQ(controlled.waits[1U].worker_index, 2U);
  EXPECT_EQ(controlled.waits[1U].progress, exits[2U]);
}

TEST(MultithreadProgramPlanTest, RejectsInvalidStepControlDependencies) {
  auto program = LinearProgram(2U);
  MultiThreadProgramPlan plan;
  for (const auto &edge : std::vector<RegionStepDependency>{{1U, 0U}, {0U, 0U}, {0U, 2U}, {2U, 1U}}) {
    program.regions[0U].step_control_dependencies = {edge};
    EXPECT_FALSE(BuildMultiThreadProgramPlan(program, {ExecTaskType::NORMAL, ExecTaskType::MEMORY}, 3U, plan));
  }
}
TEST(MultithreadProgramPlanTest, DefersBranchControlledFreeForAllHoldAddrVariants) {
  for (const auto *type : {"FreeMemory", "FreeMemHbm", "FreeBatchHbm", "FreeMemoryHoldAddr", "FreeMemHbmHoldAddr",
                           "FreeBatchHbmHoldAddr"}) {
    SCOPED_TRACE(type);
    auto program = BranchControlledFreeProgram();
    program.kernels[15U].kernel_type = type;
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, BranchControlledFreeTypes(), 3U, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 2U);
    EXPECT_EQ(plan.removed_launch_free_edges, 4U);
    EXPECT_EQ(plan.deferred_branch_free_edges, 1U);
    const auto &first = plan.branch_dispatches[0U];
    const auto &free = plan.workers[0U].units.back();
    ASSERT_EQ(free.kernel_index, 15U);
    EXPECT_TRUE(free.waits.empty());
    EXPECT_GT(plan.branch_dispatches[1U].enter_progress, first.exit_progress[2U]);
    EXPECT_EQ(free.required_launch_progress, first.exit_progress[1U]);
    EXPECT_TRUE(plan.workers[1U].units[0U].publishes_launch_progress);
    EXPECT_FALSE(plan.workers[1U].units[1U].publishes_launch_progress);
    const std::vector<uint32_t> upgraded =
        std::string(type).find("HoldAddr") == std::string::npos ? std::vector<uint32_t>{15U} : std::vector<uint32_t>{};
    EXPECT_EQ(plan.upgraded_hold_addr_free_kernels, upgraded);
  }
}

TEST(MultithreadProgramPlanTest, UsesLatestLaunchProgressAndDeduplicatesBranchFreeUpgrades) {
  auto program = BranchControlledFreeProgram();
  program.regions[0U].step_control_dependencies = {{1U, 3U}, {2U, 3U}, {1U, 3U}};
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, BranchControlledFreeTypes(), 3U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 2U);
  const auto &last = plan.branch_dispatches[1U];
  const auto &free = plan.workers[0U].units.back();
  EXPECT_EQ(plan.deferred_branch_free_edges, 2U);
  EXPECT_EQ(plan.launch_worker_index, 1U);
  EXPECT_EQ(free.required_launch_progress, last.exit_progress[1U]);
  EXPECT_EQ(plan.upgraded_hold_addr_free_kernels, (std::vector<uint32_t>{15U}));
  ExpectSingleWait(free, 2U, last.exit_progress[2U]);
  EXPECT_TRUE(plan.workers[1U].units[0U].publishes_launch_progress);
  EXPECT_TRUE(plan.workers[1U].units[1U].publishes_launch_progress);
}

void ConfigureIneligibleBranchFree(const char *type, ProgramBlock &program, std::vector<ExecTaskType> &types,
                                   size_t &threads) {
  const std::string scenario(type);
  auto &free = program.kernels[15U];
  if (scenario == "AllocMemHost" || scenario == "AccessMemCrossStream") {
    program.kernels[0U].kernel_type = type;
  } else if (scenario == "NormalProducer") {
    types[0U] = ExecTaskType::NORMAL;
  } else if (scenario == "NoInputs") {
    free.inputs.clear();
  } else if (scenario == "UnknownProducer") {
    free.inputs.push_back({9U, Om2ValueType::kGertTensorDataPtr});
  } else if (scenario == "LateProducer") {
    program.kernels[0U].outputs.clear();
    free.outputs = free.inputs;
  } else if (scenario == "FreeTensorMemory" || scenario == "EnsureTensorAtOutMemory") {
    free.kernel_type = type;
  } else if (scenario == "NormalConsumer") {
    types[15U] = ExecTaskType::NORMAL;
  } else if (scenario == "LaunchDependency") {
    program.kernel_dependencies.push_back({3U, 15U});
  } else if (scenario == "LaunchOutput") {
    program.kernels[3U].outputs = free.inputs;
  } else if (scenario == "MixedProducers") {
    program.kernels[2U].outputs = free.inputs;
    program.kernels[2U].kernel_type = "AllocMemHost";
  } else if (scenario == "CustomMemoryProducer") {
    // A custom kernel may output host memory even when it declares the memory category.
    program.kernels[0U].is_custom_kernel = true;
  } else if (scenario == "CustomKernelOnLaunchLane") {
    // Kernel 3 is the launch kernel of the first branch. GE cannot confirm that a custom kernel only submits
    // asynchronous work, so the Free keeps its wait for the LAUNCH lane.
    program.kernels[3U].is_custom_kernel = true;
  } else if (scenario == "TwoThreads") {
    threads = 2U;
    // Keep this free between the two Ifs so the next selector entry cannot satisfy the wait.
    auto &root = program.regions[0U];
    std::swap(root.steps[2U], root.steps[3U]);
    root.step_control_dependencies = {{1U, 2U}};
  }
}

TEST(MultithreadProgramPlanTest, KeepsBranchControlWaitWhenFreeOrItsProducersAreIneligible) {
  for (const auto *type :
       {"AllocMemHost", "AccessMemCrossStream", "NormalProducer", "UnknownProducer", "NoInputs", "LateProducer",
        "FreeTensorMemory", "EnsureTensorAtOutMemory", "NormalConsumer", "LaunchDependency", "LaunchOutput",
        "MixedProducers", "CustomMemoryProducer", "CustomKernelOnLaunchLane", "TwoThreads"}) {
    SCOPED_TRACE(type);
    auto program = BranchControlledFreeProgram();
    auto types = BranchControlledFreeTypes();
    size_t threads = 3U;
    ConfigureIneligibleBranchFree(type, program, types, threads);
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, threads, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 2U);
    EXPECT_EQ(plan.deferred_branch_free_edges, 0U);
    EXPECT_TRUE(plan.upgraded_hold_addr_free_kernels.empty());
    const auto &units = plan.workers[types[15U] == ExecTaskType::MEMORY ? 0U : 2U].units;
    const auto free_unit = std::find_if(units.begin(), units.end(),
                                        [](const PlannedExecutionUnit &unit) { return unit.kernel_index == 15U; });
    ASSERT_NE(free_unit, units.end());
    const auto wait = std::find_if(free_unit->waits.begin(), free_unit->waits.end(),
                                   [](const WorkerProgressRequirement &entry) { return entry.worker_index == 1U; });
    ASSERT_NE(wait, free_unit->waits.end());
    EXPECT_EQ(wait->progress, plan.branch_dispatches[0U].exit_progress[1U]);
    EXPECT_EQ(free_unit->required_launch_progress, 0U);
  }
}

TEST(MultithreadProgramPlanTest, DeferredBranchFreeAloneRequiresSubmissionWait) {
  MultiThreadProgramPlan plan;
  EXPECT_FALSE(plan.RequiresSubmissionWait());
  plan.deferred_branch_free_edges = 1U;
  EXPECT_TRUE(plan.RequiresSubmissionWait());
}

// Builds the device order program with a root launch kernel between the two dispatches. Kernel 10 consumes an
// output of kernel 2, and the first dispatch has a control dependency that leads to the second.
ProgramBlock DeviceOrderProgramWithRootLaunch() {
  auto program = DeviceOrderDispatchProgram();
  auto &dependencies = program.kernel_dependencies;
  dependencies.erase(
      std::remove_if(dependencies.begin(), dependencies.end(),
                     [](const KernelDependency &edge) { return edge.predecessor == 9U && edge.successor == 10U; }),
      dependencies.end());
  program.kernels[10U].inputs = program.kernels[2U].outputs;
  dependencies.push_back({2U, 10U});
  program.regions[0U].step_control_dependencies.push_back({1U, 3U});
  return program;
}

// Returns the unit of the given dispatch on the selector lane, or nullptr when the plan holds no such unit.
const PlannedExecutionUnit *FindDispatchUnitOnSelectorLane(const MultiThreadProgramPlan &plan, const uint32_t index) {
  const auto &units = plan.workers[2U].units;
  const auto iter = std::find_if(units.begin(), units.end(), [index](const PlannedExecutionUnit &unit) {
    return (unit.kind == ExecutionUnitKind::kBranchDispatch) && (unit.dispatch_index == index);
  });
  return iter == units.end() ? nullptr : &*iter;
}

// Returns the root launch kernel 16 on the LAUNCH lane, or nullptr when the plan holds no such unit.
const PlannedExecutionUnit *FindRootLaunchUnit(const MultiThreadProgramPlan &plan) {
  const auto &units = plan.workers[1U].units;
  const auto iter = std::find_if(units.begin(), units.end(),
                                 [](const PlannedExecutionUnit &unit) { return unit.kernel_index == 16U; });
  return iter == units.end() ? nullptr : &*iter;
}

// The control dependency from a root launch kernel to a device order successor is relaxed, because a launch
// kernel only submits asynchronous work. A custom kernel declared as launch only selects its worker lane, so the
// dependency from it is kept.
TEST(MultithreadProgramPlanTest, KeepsControlDependencyFromCustomLaunchPredecessor) {
  auto program = DeviceOrderProgramWithRootLaunch();
  program.kernels[16U].is_custom_kernel = true;

  const auto types = DeviceOrderDispatchTypes();
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 2U);
  // The dependency between the two dispatches is still relaxed. The one from the custom kernel is kept.
  const auto *const launch = FindRootLaunchUnit(plan);
  const auto *const dispatch = FindDispatchUnitOnSelectorLane(plan, 1U);
  ASSERT_NE(launch, nullptr);
  ASSERT_NE(dispatch, nullptr);
  EXPECT_TRUE(std::none_of(dispatch->waits.begin(), dispatch->waits.end(),
                           [](const WorkerProgressRequirement &entry) { return entry.worker_index == 0U; }));
  const auto wait = std::find_if(dispatch->waits.begin(), dispatch->waits.end(),
                                 [](const WorkerProgressRequirement &entry) { return entry.worker_index == 1U; });
  ASSERT_NE(wait, dispatch->waits.end());
  EXPECT_EQ(wait->progress, launch->progress);
}

TEST(MultithreadProgramPlanTest, KeepsControlDependencyFromBranchWithCustomMemoryOrLaunchKernel) {
  for (const uint32_t custom_kernel : {2U, 3U}) {
    SCOPED_TRACE(custom_kernel);
    auto program = DeviceOrderProgramWithRootLaunch();
    program.kernels[custom_kernel].is_custom_kernel = true;
    program.kernels[custom_kernel].kernel_type = "CustomKernel";

    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, DeviceOrderDispatchTypes(), 3U, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 2U);
    const auto *const dispatch = FindDispatchUnitOnSelectorLane(plan, 1U);
    ASSERT_NE(dispatch, nullptr);
    const auto worker = custom_kernel == 2U ? 0U : 1U;
    const auto wait =
        std::find_if(dispatch->waits.cbegin(), dispatch->waits.cend(),
                     [worker](const WorkerProgressRequirement &entry) { return entry.worker_index == worker; });
    ASSERT_NE(wait, dispatch->waits.cend());
    EXPECT_EQ(wait->progress, plan.branch_dispatches[0U].exit_progress[worker]);
    const auto *const root_launch = FindRootLaunchUnit(plan);
    ASSERT_NE(root_launch, nullptr);
    EXPECT_TRUE(std::none_of(dispatch->waits.begin(), dispatch->waits.end(),
                             [root_launch](const WorkerProgressRequirement &entry) {
                               return entry.worker_index == 1U && entry.progress >= root_launch->progress;
                             }));
  }
}

// GE cannot tell whether device order alone keeps a custom kernel behind a dispatch. When a branch holds a custom
// kernel, its dispatch is not a device order successor, and the control dependencies that lead to it are kept.
TEST(MultithreadProgramPlanTest, KeepsControlDependenciesWhenABranchHoldsACustomKernel) {
  auto program = DeviceOrderProgramWithRootLaunch();
  // Kernel 10 is the launch kernel in the first branch of the second dispatch.
  program.kernels[10U].is_custom_kernel = true;

  const auto types = DeviceOrderDispatchTypes();
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 2U);
  const auto *const launch = FindRootLaunchUnit(plan);
  const auto *const dispatch = FindDispatchUnitOnSelectorLane(plan, 1U);
  ASSERT_NE(launch, nullptr);
  ASSERT_NE(dispatch, nullptr);
  // The dispatch waits for the root launch kernel on the LAUNCH lane and for the first dispatch on the MEMORY lane.
  const auto launch_wait =
      std::find_if(dispatch->waits.begin(), dispatch->waits.end(),
                   [](const WorkerProgressRequirement &entry) { return entry.worker_index == 1U; });
  ASSERT_NE(launch_wait, dispatch->waits.end());
  EXPECT_EQ(launch_wait->progress, launch->progress);
  const auto memory_wait =
      std::find_if(dispatch->waits.begin(), dispatch->waits.end(),
                   [](const WorkerProgressRequirement &entry) { return entry.worker_index == 0U; });
  ASSERT_NE(memory_wait, dispatch->waits.end());
  EXPECT_EQ(memory_wait->progress, plan.branch_dispatches[0U].exit_progress[0U]);
}

TEST(MultithreadProgramPlanTest, RelaxesDeviceOrderWithoutRemovingDataWaits) {
  auto program = DeviceOrderDispatchProgram();
  auto &dependencies = program.kernel_dependencies;
  dependencies.erase(
      std::remove_if(dependencies.begin(), dependencies.end(),
                     [](const KernelDependency &edge) { return edge.predecessor == 9U && edge.successor == 10U; }),
      dependencies.end());
  program.kernels[10U].inputs = program.kernels[2U].outputs;
  dependencies.push_back({2U, 10U});
  program.regions[0U].step_control_dependencies.push_back({1U, 3U});

  const auto types = DeviceOrderDispatchTypes();
  MultiThreadProgramPlan plan;
  for (size_t threads : {3U, 4U}) {
    SCOPED_TRACE(threads);
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, threads, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 2U);
    const auto &first = plan.branch_dispatches[0U];
    const auto &second = plan.branch_dispatches[1U];
    const auto &selector = plan.workers[2U].units.back();
    if (threads == 3U) {
      EXPECT_TRUE(selector.waits.empty());
    } else {
      ExpectSingleWait(selector, 3U, first.exit_progress[3U]);
    }
    const auto &launch = second.branches[0U].workers[1U].units[0U];
    ExpectSingleWait(launch, 0U, first.exit_progress[0U]);
  }

  // A root LAUNCH can also be a genuine producer for the selector and condition.
  program.regions[0U].steps[3U].if_info.selector_chain_index = 79U;
  program.kernels[16U].outputs = {{79U, Om2ValueType::kUInt32T}};
  dependencies.push_back({2U, 8U});
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
  const auto &selector = plan.workers[2U].units.back();
  ASSERT_EQ(selector.waits.size(), 2U);
  EXPECT_EQ(selector.waits[0U].worker_index, 0U);
  EXPECT_EQ(selector.waits[0U].progress, plan.branch_dispatches[0U].exit_progress[0U]);
  EXPECT_EQ(selector.waits[1U].worker_index, 1U);
  EXPECT_EQ(selector.waits[1U].progress, plan.workers[1U].units[1U].progress);
}

TEST(MultithreadProgramPlanTest, PreservesDeviceOrderForIneligibleSuccessorBranchesAndTwoThreads) {
  for (const auto *reason :
       {"TwoThreads", "ExternalFree", "OtherBranchProducer", "MissingProducer", "NoInputs", "EnsureTensorAtOutMemory",
        "AllocMemHost", "AllocModelOutTensor", "SyncStream", "CopyD2H", "CustomHostOp"}) {
    SCOPED_TRACE(reason);
    auto program = DeviceOrderDispatchProgram();
    const std::string scenario(reason);
    size_t threads = 3U;
    if (scenario == "TwoThreads") {
      threads = 2U;
    } else if (scenario == "ExternalFree") {
      program.kernels[11U].kernel_type = "FreeMemory";
      program.kernels[11U].inputs = program.kernels[0U].outputs;
    } else if (scenario == "OtherBranchProducer") {
      program.kernels[12U].outputs = program.kernels[9U].outputs;
    } else if (scenario == "MissingProducer") {
      program.kernels[9U].outputs.clear();
    } else if (scenario == "NoInputs") {
      program.kernels[11U].inputs.clear();
    } else if (scenario == "EnsureTensorAtOutMemory" || scenario == "AllocMemHost" ||
               scenario == "AllocModelOutTensor") {
      program.kernels[9U].kernel_type = reason;
    } else if (scenario == "CustomHostOp") {
      program.kernels[19U].kernel_type = reason;
    } else {
      program.kernels[8U].kernel_type = reason;
    }
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, DeviceOrderDispatchTypes(), threads, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 2U);
    const auto &selector = plan.workers[threads - 1U].units.back();
    ASSERT_EQ(selector.waits.size(), threads - 1U);
    EXPECT_EQ(selector.waits[0U].worker_index, 0U);
    EXPECT_EQ(selector.waits[0U].progress, plan.branch_dispatches[0U].exit_progress[0U]);
    if (threads == 3U) {
      EXPECT_EQ(selector.waits[1U].worker_index, 1U);
      EXPECT_EQ(selector.waits[1U].progress, plan.workers[1U].units[1U].progress);
    }
  }
}

TEST(MultithreadProgramPlanTest, PreservesIncomingControlFromMemoryAndNormalKernels) {
  for (const auto type : {ExecTaskType::MEMORY, ExecTaskType::NORMAL}) {
    auto program = DeviceOrderDispatchProgram();
    program.regions[0U].step_control_dependencies = {{2U, 3U}};
    auto types = DeviceOrderDispatchTypes();
    types[0U] = ExecTaskType::NORMAL;
    types[16U] = type;
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 4U, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 2U);
    const size_t source_lane = type == ExecTaskType::MEMORY ? 0U : 3U;
    ASSERT_EQ(plan.workers[source_lane].units[1U].kernel_index, 16U);
    ExpectSingleWait(plan.workers[2U].units.back(), source_lane, plan.workers[source_lane].units[1U].progress);
  }
}

TEST(MultithreadProgramPlanTest, PrunesOnlyAlreadySatisfiedRootWaitsOnTheSameLane) {
  auto program = LinearProgram(6U);
  program.kernel_dependencies = {{0U, 1U}, {0U, 3U}, {2U, 4U}, {2U, 5U}};
  const std::vector<ExecTaskType> types = {ExecTaskType::MEMORY, ExecTaskType::NORMAL, ExecTaskType::MEMORY,
                                           ExecTaskType::NORMAL, ExecTaskType::NORMAL, ExecTaskType::NORMAL};
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
  const auto &units = plan.workers[2U].units;
  ASSERT_EQ(units.size(), 4U);
  ExpectSingleWait(units[0U], 0U, 1U);
  EXPECT_TRUE(units[1U].waits.empty());
  ExpectSingleWait(units[2U], 0U, 2U);
  EXPECT_TRUE(units[3U].waits.empty());
}

TEST(MultithreadProgramPlanTest, PrunesBranchWaitCoveredBySelectorEntryProgress) {
  auto program = LinearProgram(8U);
  program.plan_type = ProgramPlanType::kStructuredTopological;
  const auto branch = AppendDispatchCandidate(program, 1U);
  program.regions[0U].steps = {KernelStep(0U), branch};
  program.kernel_dependencies.insert(program.kernel_dependencies.end(), {{0U, 2U}, {0U, 5U}});
  std::vector<ExecTaskType> types = {ExecTaskType::NORMAL};
  types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
  MultiThreadProgramPlan plan;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
  ASSERT_EQ(plan.branch_dispatches.size(), 1U);
  const auto &dispatch = plan.branch_dispatches[0U];
  EXPECT_EQ(dispatch.enter_progress, 2U);
  for (const auto &subplan : dispatch.branches) {
    const auto &allocation = subplan.workers[0U].units.front();
    EXPECT_TRUE(allocation.waits.empty());
    // The selector entry wait does not cover the allocation on the MEMORY lane.
    ExpectSingleWait(subplan.workers[1U].units.front(), 0U, allocation.progress);
  }
}

TEST(MultithreadProgramPlanTest, IntersectsUnequalBranchProgressBeforePruningRootWaits) {
  for (bool shared_wait : {false, true}) {
    SCOPED_TRACE(shared_wait);
    auto program = LinearProgram(12U);
    program.plan_type = ProgramPlanType::kStructuredTopological;
    const auto branch = AppendDispatchCandidate(program, 2U);
    program.regions[0U].steps = {KernelStep(0U), KernelStep(1U), branch, KernelStep(9U), KernelStep(10U)};
    program.regions[branch.if_info.branches[0U].region_index].steps.push_back(KernelStep(11U));
    program.kernel_dependencies.insert(program.kernel_dependencies.end(), {{0U, 3U}, {1U, 11U}, {0U, 9U}, {1U, 10U}});
    if (shared_wait) {
      program.kernel_dependencies.push_back({0U, 6U});
    }
    std::vector<ExecTaskType> types = {ExecTaskType::LAUNCH, ExecTaskType::LAUNCH};
    types.insert(types.end(), kBranchTypes.begin(), kBranchTypes.end());
    types.insert(types.end(), 3U, ExecTaskType::MEMORY);
    MultiThreadProgramPlan plan;
    ASSERT_TRUE(BuildMultiThreadProgramPlan(program, types, 3U, plan));
    ASSERT_EQ(plan.branch_dispatches.size(), 1U);
    const auto &dispatch = plan.branch_dispatches[0U];
    EXPECT_EQ(dispatch.branches[0U].workers[0U].units.size(), 3U);
    EXPECT_EQ(dispatch.branches[1U].workers[0U].units.size(), 2U);
    ExpectSingleWait(dispatch.branches[0U].workers[0U].units.back(), 1U, 2U);
    const auto &memory = plan.workers[0U].units;
    ASSERT_EQ(memory.size(), 3U);
    if (shared_wait) {
      EXPECT_TRUE(memory[1U].waits.empty());
    } else {
      ExpectSingleWait(memory[1U], 1U, 1U);
    }
    ExpectSingleWait(memory[2U], 1U, 2U);
  }
}

}  // namespace om2
}  // namespace gert
