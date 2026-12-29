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
#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"
#include "common/om2/dynamic_codegen/plan_emitter.h"
#include "common/om2/dynamic_runtime/om2_dyn_runtime_api.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/kernel_tags.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/critical_section_config.h"
#include "register/kernel_registry.h"

namespace gert {
namespace om2 {
namespace {
ge::graphStatus MtFactNoOp(KernelContext *) {
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(MtFactCustomMemory).RunFunc(MtFactNoOp).ConcurrentCriticalSectionKey(kKernelUseMemory);
REGISTER_KERNEL(MtFactCustomLaunch).RunFunc(MtFactNoOp).ConcurrentCriticalSectionKey(kKernelLaunch);

ProgramBlock InputProgram(const std::vector<std::string> &types) {
  ProgramBlock program;
  program.root_region_index = 0U;
  program.regions.resize(1U);
  for (const auto &type : types) {
    KernelProgramInfo kernel;
    kernel.kernel_type = type;
    kernel.execution_node_name = type;
    program.kernels.push_back(kernel);
    ProgramStep step;
    step.kernel_index = program.kernels.size() - 1U;
    program.regions[0U].steps.push_back(step);
  }
  return program;
}

uint32_t InputRoleAt(const MultiThreadScheduleDescStorage &storage, size_t kernel, size_t workers) {
  return static_cast<uint32_t>(::om2::multithread::InputWorkerRole(storage.roles[kernel], workers == 3U));
}
}  // namespace

TEST(MtInputSchemaTest, RetainsAlternativesAndExplicitConditionOverride) {
  auto program = InputProgram({"Data", "LaunchKernelV2", "FreeMemoryHoldAddr", "Data", "Data"});
  program.plan_type = ProgramPlanType::kStructuredTopological;
  program.kernels[0U].outputs = {{3U, Om2ValueType::kUInt32T}};
  program.regions.resize(4U);
  program.regions[1U].steps = {program.regions[0U].steps[0U]};
  program.regions[2U].steps = {program.regions[0U].steps[1U], program.regions[0U].steps[2U]};
  program.regions[3U].steps = {program.regions[0U].steps[4U]};
  ProgramStep branch;
  branch.kind = ProgramStepKind::kIf;
  branch.condition_region_index = 1U;
  branch.if_info.condition_region_index = 2U;
  branch.if_info.selector_chain_index = 3U;
  branch.if_info.selector_value_type = Om2ValueType::kUInt32T;
  branch.if_info.branches = {{7U, 2U}, {99U, 3U}};
  program.regions[0U].steps = {branch, program.regions[0U].steps[3U]};
  program.kernel_dependencies = {{0U, 3U}, {1U, 2U}, {0U, 3U}};
  program.restored_launch_free_edges = {{1U, 2U}};
  MultiThreadScheduleDescStorage input;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, input), ge::GRAPH_SUCCESS);
  ASSERT_EQ(input.ifs.size(), 1U);
  EXPECT_EQ(input.ifs[0U].condition_region, 1U);
  EXPECT_EQ(input.ifs[0U].selector_chain, 3U);
  ASSERT_EQ(input.alternatives.size(), 2U);
  EXPECT_EQ(input.alternatives[0U].selector_value, 7U);
  EXPECT_EQ(input.alternatives[0U].region, 2U);
  EXPECT_EQ(input.alternatives[1U].selector_value, 99U);
  EXPECT_EQ(input.alternatives[1U].region, 3U);
  EXPECT_EQ(program.kernel_dependencies.size(), 3U);
  EXPECT_EQ(program.kernels[0U].outputs[0U].chain_index, 3U);
}

TEST(MtInputSchemaTest, ClassificationMatchesRegistryForEveryRequestedRole) {
  const std::vector<std::string> types = {
      "BuildTensor",          "BuildTensorStorage", "BuildTensorPureShape", "AllocMemHbm",        "AllocMemHost",
      "AccessMemCrossStream", "InferShape",         "FreeMemory",           "FreeMemHbmHoldAddr", "FreeBatchHbm",
      "UnknownMtKernel",      "MtFactCustomMemory", "MtFactCustomLaunch"};
  auto program = InputProgram(types);
  for (size_t i = 10U; i < types.size(); ++i) {
    program.kernels[i].is_custom_kernel = true;
  }
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  static_assert(sizeof(::om2::multithread::InputRole) == 1U, "One byte per kernel role");
  ASSERT_EQ(storage.roles.size(), types.size());
  for (size_t workers : {2U, 3U, 4U, 10U}) {
    for (size_t i = 0U; i < types.size(); ++i) {
      EXPECT_EQ(InputRoleAt(storage, i, workers), static_cast<uint32_t>(ClassifyKernelTask(types[i].c_str(), workers)));
    }
  }
}

TEST(MtInputSchemaTest, CustomNamesSelectRolesWithoutBuiltinTypeSemantics) {
  auto program = InputProgram({"FreeMemory", "AllocMemHbm", "FreeMemoryHoldAddr"});
  const char *names[] = {"MtFactCustomMemory", "MtFactCustomLaunch", "UnknownMtKernel"};
  for (size_t i = 0U; i < 3U; ++i) {
    program.kernels[i].is_custom_kernel = true;
    program.kernels[i].execution_node_name = names[i];
  }
  MultiThreadScheduleDescStorage input;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, input), ge::GRAPH_SUCCESS);
  EXPECT_EQ(InputRoleAt(input, 0U, 3U), 1U);
  EXPECT_EQ(InputRoleAt(input, 1U, 3U), 2U);
  EXPECT_EQ(InputRoleAt(input, 2U, 3U), 0U);
  const auto roles = input.roles;
  for (auto &kernel : program.kernels) {
    kernel.kernel_type = "SameCustomMetadataType";
  }
  ASSERT_EQ(BuildMultiThreadScheduleDesc(program, input), ge::GRAPH_SUCCESS);
  EXPECT_EQ(input.roles, roles);
  EXPECT_TRUE(input.hold.empty());
}

TEST(MtInputSchemaTest, EmitsThreadIndependentArraysAndEmptyViews) {
  MultiThreadScheduleDescStorage storage;
  codegen_detail::PlanArrays data;
  const auto empty = codegen_detail::EmitMultiThreadScheduleDesc(storage, data);
  EXPECT_NE(empty.find("nullptr"), std::string::npos);
  ASSERT_EQ(BuildMultiThreadScheduleDesc(InputProgram({"Data"}), storage), ge::GRAPH_SUCCESS);
  const auto nonempty = codegen_detail::EmitMultiThreadScheduleDesc(storage, data);
  EXPECT_NE(nonempty.find("kSharedArray"), std::string::npos);
  EXPECT_EQ(nonempty.find("worker"), std::string::npos);
}

TEST(MtInputSchemaTest, FailedExtractionClearsPreviouslyPopulatedOutput) {
  MultiThreadScheduleDescStorage storage;
  ASSERT_EQ(BuildMultiThreadScheduleDesc(InputProgram({"Data"}), storage), ge::GRAPH_SUCCESS);
  auto program = InputProgram({"Data"});
  program.regions[0U].steps[0U].kind = ProgramStepKind::kWhile;
  EXPECT_NE(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
  EXPECT_TRUE(storage.roles.empty());
  EXPECT_TRUE(storage.edges.empty());
}

TEST(MtInputSchemaTest, UnsafeRestoredPairsRetainOriginalWait) {
  for (uint32_t variant = 0U; variant < 4U; ++variant) {
    auto program = InputProgram({"MtFactCustomLaunch", variant == 3U ? "FreeMemory" : "FreeMemoryHoldAddr"});
    auto &free = program.kernels[1U];
    free.is_custom_kernel = variant == 1U;
    free.execution_node_name = "MtFactCustomMemory";
    free.impl_type = variant == 2U ? KernelImplType::kCodegenImpl : KernelImplType::kRunFuncImpl;
    program.kernel_dependencies = {{0U, 1U}};
    program.restored_launch_free_edges = {{0U, 1U}};
    MultiThreadScheduleDescStorage storage;
    ASSERT_EQ(BuildMultiThreadScheduleDesc(program, storage), ge::GRAPH_SUCCESS);
    EXPECT_EQ(storage.hard_count, variant == 0U ? 0U : 1U);
    EXPECT_EQ(program.restored_launch_free_edges.size(), 1U);
    ::om2::multithread::MultiThreadScheduleDescControl control{};
    const auto input = storage.View(control);
    ::om2::KernelDef kernels[2U]{};
    kernels[0U].impl_type = ::om2::kRunFuncImpl;
    kernels[1U].impl_type = static_cast<uint32_t>(free.impl_type);
    ::om2::multithread::MultiThreadSchedule schedule;
    ::om2::multithread::Diagnostic diagnostic;
    ASSERT_EQ(::om2::multithread::BuildMultiThreadSchedule(input, {kernels, 2U}, 3U, schedule, diagnostic),
              ::om2::multithread::BuildStatus::kOk);
    const bool wait = std::any_of(schedule.rows.begin(), schedule.rows.end(), [](const auto &row) {
      return row.op == ::om2::multithread::ScheduleOp::kWait && row.a == 1U;
    });
    EXPECT_EQ(wait, variant != 0U);
  }
}
}  // namespace om2
}  // namespace gert
