/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// Test-only unfused row reference extracted from exec_emitter.cc at 60f3e5412c.
// The old fusion branch and executable island methods are intentionally omitted:
// these fixtures compare unfused row/offset serialization, never production codegen.
#ifndef GE_TESTS_OM2_REFERENCE_LEGACY_ROWS_H_
#define GE_TESTS_OM2_REFERENCE_LEGACY_ROWS_H_
#include <set>
#include <sstream>
#include <unordered_set>
#include "multithread_program_plan.h"
namespace gert {
namespace om2 {
namespace legacy_rows {
struct DynamicProgramModel {
  MultiThreadProgramPlan main_multithread_plan;
  std::vector<KernelProgramInfo> main;
  std::vector<ProgramRegion> main_regions;
  uint32_t main_root_region_index = 0U;
  std::set<std::pair<size_t, uint32_t>> observed_progress;
};
enum class MtRowOp : uint32_t {
  kWait = 0U,
  kRunKernel = 1U,
  kRunIsland = 2U,
  kRunKernelImpl = 3U,
  kRunBranchDispatch = 4U
};

struct GeneratedMtRow {
  MtRowOp op = MtRowOp::kWait;
  uint32_t a = 0U;
  uint32_t b = 0U;
  uint32_t c = 0U;
};

struct MtSupportTables {
  std::vector<GeneratedMtRow> rows;
  std::vector<size_t> worker_offsets;
  std::vector<size_t> branch_offsets;
  std::unordered_set<uint32_t> island_cases;
};

uint32_t PublishedProgress(const DynamicProgramModel &program_model, size_t lane, uint32_t progress) {
  return program_model.observed_progress.count({lane, progress}) != 0U ? progress : 0U;
}

bool AppendMtKernel(const DynamicProgramModel &program_model, MtSupportTables &tables, size_t lane,
                    const PlannedExecutionUnit &unit) {
  auto &rows = tables.rows;
  if (unit.kernel_index >= program_model.main.size()) {
    return false;
  }
  const auto &kernel = program_model.main[unit.kernel_index];
  auto op = MtRowOp::kRunKernel;
  if (kernel.impl_type == KernelImplType::kCodegenImpl) {
    op = MtRowOp::kRunKernelImpl;
  } else if (kernel.impl_type != KernelImplType::kRunFuncImpl) {
    return false;
  }
  rows.push_back(
      {op, unit.kernel_index, unit.required_launch_progress, PublishedProgress(program_model, lane, unit.progress)});
  return true;
}

void AppendMtWaits(MtSupportTables &tables, const PlannedExecutionUnit &unit, uint32_t unit_id) {
  auto &rows = tables.rows;
  for (const auto &wait : unit.waits) {
    rows.push_back({MtRowOp::kWait, static_cast<uint32_t>(wait.worker_index), wait.progress, unit_id});
  }
}

bool CollectMtWorkerRows(const DynamicProgramModel &program_model, MtSupportTables &tables) {
  auto &rows = tables.rows;
  auto &worker_offsets = tables.worker_offsets;
  auto &island_cases = tables.island_cases;
  for (size_t worker_index = 0U; worker_index < program_model.main_multithread_plan.workers.size(); ++worker_index) {
    const auto &worker = program_model.main_multithread_plan.workers[worker_index];
    worker_offsets.push_back(rows.size());
    for (size_t local_index = 0U; local_index < worker.units.size(); ++local_index) {
      const auto &unit = worker.units[local_index];
      const uint32_t unit_id =
          (unit.kind == ExecutionUnitKind::kKernel) ? unit.kernel_index : ((1U << 31) | unit.root_step_index);
      AppendMtWaits(tables, unit, unit_id);
      if (unit.kind == ExecutionUnitKind::kKernel) {
        if (!AppendMtKernel(program_model, tables, worker_index, unit)) {
          return false;
        }
      } else if (unit.kind == ExecutionUnitKind::kBranchDispatch) {
        rows.push_back({MtRowOp::kRunBranchDispatch, unit.dispatch_index, 0U,
                        PublishedProgress(program_model, worker_index, unit.progress)});
      } else {
        if (unit.root_step_index >= program_model.main_regions[program_model.main_root_region_index].steps.size()) {
          return false;
        }
        island_cases.insert(unit.root_step_index);
        rows.push_back(GeneratedMtRow{MtRowOp::kRunIsland, unit.root_step_index, 0U, unit.progress});
      }
    }
  }
  worker_offsets.push_back(rows.size());

  return true;
}

bool CollectMtBranchWorkerRows(const DynamicProgramModel &program_model, MtSupportTables &tables,
                               const PlannedBranchSubPlan &branch) {
  for (size_t lane = 0U; lane < branch.workers.size(); ++lane) {
    tables.branch_offsets.push_back(tables.rows.size());
    for (const auto &unit : branch.workers[lane].units) {
      AppendMtWaits(tables, unit, unit.kernel_index);
      if (!AppendMtKernel(program_model, tables, lane, unit)) {
        return false;
      }
    }
  }
  return true;
}

bool CollectMtBranchRows(const DynamicProgramModel &program_model, MtSupportTables &tables,
                         std::ostringstream & /*methods*/) {
  const auto &dispatches = program_model.main_multithread_plan.branch_dispatches;
  for (size_t d = 0U; d < dispatches.size(); ++d) {
    for (const auto &branch : dispatches[d].branches) {
      if (!CollectMtBranchWorkerRows(program_model, tables, branch)) {
        return false;
      }
    }
  }
  return true;
}

void EmitMtStaticTables(const MtSupportTables &tables, std::ostream &methods) {
  auto &rows = tables.rows;
  auto &worker_offsets = tables.worker_offsets;
  auto &branch_offsets = tables.branch_offsets;
  if (!branch_offsets.empty()) {
    methods << "  static constexpr size_t kWmtBranchOffsets[] = {";
    for (const auto offset : branch_offsets) {
      methods << offset << "U, ";
    }
    methods << rows.size() << "U};\n";
  }

  methods << "  static constexpr ScheduleRow kWmtRows[] = {\n";
  constexpr const char *op_names[] = {"kWait", "kRunKernel", "kRunIsland", "kRunKernelImpl", "kRunBranchDispatch"};
  for (const auto &row : rows) {
    methods << "    ScheduleRow{ScheduleOp::" << op_names[static_cast<size_t>(row.op)] << ", " << row.a << "U, "
            << row.b << "U, " << row.c << "U},\n";
  }
  methods << "  };\n"
          << "  static constexpr size_t kWmtWorkerOffsets[] = {";
  for (size_t worker_index = 0U; worker_index < worker_offsets.size(); ++worker_index) {
    if (worker_index > 0U) {
      methods << ", ";
    }
    methods << worker_offsets[worker_index] << "U";
  }
  methods << "};\n";
}

inline std::string EmitRows(const DynamicProgramModel &model) {
  MtSupportTables tables;
  std::ostringstream output;
  if (!CollectMtWorkerRows(model, tables) || !CollectMtBranchRows(model, tables, output)) {
    return {};
  }
  EmitMtStaticTables(tables, output);
  return output.str();
}
}  // namespace legacy_rows
}  // namespace om2
}  // namespace gert
#endif
