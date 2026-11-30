/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_MULTITHREAD_PROGRAM_PLAN_H_
#define AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_MULTITHREAD_PROGRAM_PLAN_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "common/om2/dynamic_codegen/info_collect/program_info.h"
#include "core/executor/multi_thread_topological/executor/schedule/task/exec_task_type.h"

namespace gert {
namespace om2 {
struct WorkerProgressRequirement {
  size_t worker_index = 0U;
  uint32_t progress = 0U;
};

enum class ExecutionUnitKind : uint8_t {
  kKernel,
  kStructuredIsland,
  kBranchDispatch,
};

struct PlannedExecutionUnit {
  ExecutionUnitKind kind = ExecutionUnitKind::kKernel;
  uint32_t kernel_index = kInvalidProgramIndex;
  uint32_t root_step_index = kInvalidProgramIndex;
  std::vector<WorkerProgressRequirement> waits;
  uint32_t required_launch_progress = 0U;
  bool publishes_launch_progress = false;
  uint32_t progress = 0U;
  uint32_t dispatch_index = kInvalidProgramIndex;
};

struct StaticWorkerPlan {
  ExecTaskType type = ExecTaskType::NORMAL;
  std::vector<PlannedExecutionUnit> units;
};

struct PlannedBranchSubPlan {
  uint32_t selector_value = kInvalidProgramIndex;
  uint32_t region_index = kInvalidProgramIndex;
  std::vector<StaticWorkerPlan> workers;
};

struct PlannedBranchDispatch {
  uint32_t root_step_index = kInvalidProgramIndex;
  uint32_t condition_region_index = kInvalidProgramIndex;
  uint32_t selector_chain_index = kInvalidProgramIndex;
  size_t selector_worker_index = 0U;
  uint32_t enter_progress = 0U;
  std::vector<uint32_t> exit_progress;
  std::vector<PlannedBranchSubPlan> branches;
};

struct MultiThreadProgramPlan {
  std::vector<StaticWorkerPlan> workers;
  size_t launch_worker_index = 0U;
  size_t removed_launch_free_edges = 0U;
  std::vector<PlannedBranchDispatch> branch_dispatches;
  std::vector<uint32_t> upgraded_hold_addr_free_kernels;
  size_t deferred_branch_free_edges = 0U;
  size_t relaxed_device_order_branch_edges = 0U;

  bool RequiresSubmissionWait() const {
    return removed_launch_free_edges != 0U || deferred_branch_free_edges != 0U;
  }
};

bool BuildMultiThreadProgramPlan(const ProgramBlock &program, const std::vector<ExecTaskType> &kernel_types,
                                 size_t thread_num, MultiThreadProgramPlan &plan);
}  // namespace om2
}  // namespace gert

#endif  // AIR_CXX_BASE_COMMON_OM2_DYNAMIC_CODEGEN_MULTITHREAD_PROGRAM_PLAN_H_
