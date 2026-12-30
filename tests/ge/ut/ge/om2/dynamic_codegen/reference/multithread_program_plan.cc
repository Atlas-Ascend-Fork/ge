/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "multithread_program_plan.h"

#include <algorithm>
#include <array>
#include <limits>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/builder/node_types.h"
#include "framework/common/debug/ge_log.h"

namespace gert {
namespace om2 {
namespace {
struct UnitLocation {
  size_t worker_index = 0U;
  uint32_t progress = 0U;
  size_t order = 0U;
};

struct KernelLocation {
  size_t root_unit_index = 0U;
  size_t branch_index = kInvalidProgramIndex;
  size_t branch_unit_index = 0U;
};

using KernelPair = std::pair<uint32_t, uint32_t>;
using ChainProducers = std::unordered_multimap<uint32_t, uint32_t>;

bool HasHoldAddrVariant(const std::string &type) {
  return type == "FreeMemory" || type == "FreeMemHbm" || type == "FreeBatchHbm";
}

bool IsHoldAddrFree(const std::string &type) {
  return type == "FreeMemoryHoldAddr" || type == "FreeMemHbmHoldAddr" || type == "FreeBatchHbmHoldAddr";
}

bool HasDeviceMemoryProducers(const KernelProgramInfo &free, size_t free_order, const ProgramBlock &program,
                              const std::vector<ExecTaskType> &types, const ChainProducers &chain_producers,
                              const std::unordered_map<uint32_t, KernelLocation> &kernel_locations,
                              const std::vector<UnitLocation> &unit_locations) {
  if (free.inputs.empty()) {
    return false;
  }
  for (const auto &input : free.inputs) {
    if (input.chain_index == kInvalidProgramIndex) {
      return false;
    }
    const auto producers = chain_producers.equal_range(input.chain_index);
    bool has_earlier_producer = false;
    for (auto it = producers.first; it != producers.second; ++it) {
      const uint32_t producer = it->second;
      if (unit_locations[kernel_locations.at(producer).root_unit_index].order >= free_order) {
        continue;
      }
      const auto &producer_kernel = program.kernels[producer];
      const auto &type = producer_kernel.kernel_type;
      // This also rejects any shared output of the predecessor dispatch's LAUNCH lane.
      // A custom kernel may output host memory even when it declares the memory category.
      if (types[producer] != ExecTaskType::MEMORY || producer_kernel.is_custom_kernel ||
          IsAllocHostNode(type.c_str()) || type == "AccessMemCrossStream") {
        return false;
      }
      has_earlier_producer = true;
    }
    if (!has_earlier_producer) {
      return false;
    }
  }
  return true;
}

// A custom kernel's category does not establish that its worker can safely run ahead of a control dependency.
bool BranchWorkerHoldsCustomKernel(const PlannedBranchDispatch &dispatch, const ProgramBlock &program, size_t worker) {
  for (const auto &branch : dispatch.branches) {
    for (const auto &unit : branch.workers[worker].units) {
      if (program.kernels[unit.kernel_index].is_custom_kernel) {
        return true;
      }
    }
  }
  return false;
}

bool IsHostPreparationKernel(const std::string &type) {
  static constexpr std::array kTypes = {"CalcTensorSizeFromShape",
                                        "CalcTensorSizeFromStorage",
                                        "CalcUnalignedTensorSizeFromStorage",
                                        "CheckOutputShapesEmpty",
                                        "InferShape",
                                        "CompatibleInferShape",
                                        "InferShapeRange",
                                        "CompatibleInferShapeRange",
                                        "GatherShapesKernel",
                                        "Tiling",
                                        "CacheableTiling",
                                        "CompatibleTiling",
                                        "TilingAppendDfxInfo",
                                        "TilingAppendWorkspace",
                                        "PrepareTilingFwkData",
                                        "PrepareCacheableTilingFwkData",
                                        "GetSymbolTilingCacheKey",
                                        "AppendCoreTypeToPlatform",
                                        "ResolveKernelFuncHandle",
                                        "GenIndexForIf",
                                        "GenIndexForCase",
                                        "NoOp",
                                        "IdentityShape",
                                        "IdentityAddr",
                                        "IdentityShapeAndAddr",
                                        "BuildShapeTensorData"};
  return std::find(kTypes.cbegin(), kTypes.cend(), type) != kTypes.cend();
}

bool IsBranchLocalFree(const KernelProgramInfo &kernel, size_t dispatch_order, size_t branch_index,
                       const ChainProducers &chain_producers,
                       const std::unordered_map<uint32_t, KernelLocation> &kernel_locations,
                       const std::vector<UnitLocation> &unit_locations) {
  if ((!HasHoldAddrVariant(kernel.kernel_type) && !IsHoldAddrFree(kernel.kernel_type)) || kernel.inputs.empty()) {
    return false;
  }
  for (const auto &input : kernel.inputs) {
    if (input.chain_index == kInvalidProgramIndex) {
      return false;
    }
    const auto producers = chain_producers.equal_range(input.chain_index);
    bool has_local_producer = false;
    for (auto it = producers.first; it != producers.second; ++it) {
      const auto &producer = kernel_locations.at(it->second);
      const auto order = unit_locations[producer.root_unit_index].order;
      if (order > dispatch_order) {
        continue;
      }
      if (order != dispatch_order || producer.branch_index != branch_index) {
        return false;
      }
      has_local_producer = true;
    }
    if (!has_local_producer) {
      return false;
    }
  }
  return true;
}

bool IsDeviceOrderSuccessor(const PlannedBranchDispatch &dispatch, const ProgramBlock &program,
                            const std::vector<ExecTaskType> &types, const ChainProducers &chain_producers,
                            const std::unordered_map<uint32_t, KernelLocation> &kernel_locations,
                            const std::vector<UnitLocation> &unit_locations) {
  if (dispatch.condition_region_index != kInvalidProgramIndex) {
    for (const auto &step : program.regions[dispatch.condition_region_index].steps) {
      if (!IsHostPreparationKernel(program.kernels[step.kernel_index].kernel_type)) {
        return false;
      }
    }
  }
  for (size_t b = 0U; b < dispatch.branches.size(); ++b) {
    for (const auto &step : program.regions[dispatch.branches[b].region_index].steps) {
      const auto &kernel = program.kernels[step.kernel_index];
      // A custom kernel declared as launch only selects its worker lane. GE cannot tell whether device order
      // alone keeps it behind the dispatch, so a branch holding it is not a device order successor.
      if (kernel.is_custom_kernel) {
        return false;
      }
      switch (types[step.kernel_index]) {
        case ExecTaskType::LAUNCH:
          break;
        case ExecTaskType::NORMAL:
          if (!IsHostPreparationKernel(kernel.kernel_type)) {
            return false;
          }
          break;
        case ExecTaskType::MEMORY:
          if (kernel.kernel_type != "AllocMemHbm" && kernel.kernel_type != "AllocBatchHbm" &&
              !IsBranchLocalFree(kernel, dispatch.root_step_index, b, chain_producers, kernel_locations,
                                 unit_locations)) {
            return false;
          }
          break;
        default:
          return false;
      }
    }
  }
  return true;
}

uint32_t GetConditionRegion(const ProgramStep &step) {
  return step.condition_region_index != kInvalidProgramIndex ? step.condition_region_index
                                                             : step.if_info.condition_region_index;
}

bool CollectRegionKernels(const ProgramBlock &program, const uint32_t region_index,
                          std::vector<uint32_t> &kernel_indices, std::vector<uint32_t> &active_regions) {
  if ((region_index >= program.regions.size()) ||
      (std::find(active_regions.cbegin(), active_regions.cend(), region_index) != active_regions.cend())) {
    return false;
  }
  active_regions.push_back(region_index);
  const auto &region = program.regions[region_index];
  for (const auto &step : region.steps) {
    if (step.kind == ProgramStepKind::kKernel) {
      if (step.kernel_index >= program.kernels.size()) {
        return false;
      }
      kernel_indices.push_back(step.kernel_index);
      continue;
    }
    if (step.kind == ProgramStepKind::kIf) {
      const auto condition_region = GetConditionRegion(step);
      if (condition_region != kInvalidProgramIndex &&
          !CollectRegionKernels(program, condition_region, kernel_indices, active_regions)) {
        return false;
      }
      for (const auto &branch : step.if_info.branches) {
        if (!CollectRegionKernels(program, branch.region_index, kernel_indices, active_regions)) {
          return false;
        }
      }
      continue;
    }
    return false;
  }
  active_regions.pop_back();
  return true;
}

size_t GetNormalWorkerIndex(const size_t thread_num) {
  return thread_num > 2U ? 2U : 1U;
}

ExecTaskType GetWorkerType(const size_t worker_index, const size_t thread_num) {
  if (worker_index == 0U) {
    return ExecTaskType::MEMORY;
  }
  if ((thread_num > 2U) && (worker_index == 1U)) {
    return ExecTaskType::LAUNCH;
  }
  return ExecTaskType::NORMAL;
}
size_t GetKernelWorker(ExecTaskType type, size_t thread_num, size_t &next_normal_worker) {
  switch (type) {
    case ExecTaskType::MEMORY:
      return 0U;
    case ExecTaskType::LAUNCH:
      return 1U;
    case ExecTaskType::NORMAL: {
      // Round-robin keeps normal work balanced without changing the typed lanes.
      const size_t first = GetNormalWorkerIndex(thread_num);
      return first + (next_normal_worker++ % (thread_num - first));
    }
    default:
      return thread_num;
  }
}

bool CanRemoveLaunchFreeWait(const ProgramBlock &program, const std::vector<ExecTaskType> &types,
                             const KernelDependency &edge, const UnitLocation &launch, const UnitLocation &free) {
  if (types[edge.predecessor] != ExecTaskType::LAUNCH || types[edge.successor] != ExecTaskType::MEMORY ||
      launch.order >= free.order || launch.worker_index == free.worker_index) {
    return false;
  }
  const auto &outputs = program.kernels[edge.predecessor].outputs;
  const auto &inputs = program.kernels[edge.successor].inputs;
  return std::none_of(outputs.cbegin(), outputs.cend(), [&](const auto &output) {
    return std::any_of(inputs.cbegin(), inputs.cend(),
                       [&](const auto &input) { return input.chain_index == output.chain_index; });
  });
}

void SetLaunchFreeProgress(PlannedExecutionUnit &launch, PlannedExecutionUnit &free) {
  free.required_launch_progress = std::max(free.required_launch_progress, launch.progress);
  launch.publishes_launch_progress = true;
}

void AddWait(const UnitLocation &predecessor, const UnitLocation &successor, PlannedExecutionUnit &unit) {
  if (predecessor.worker_index == successor.worker_index) {
    return;
  }
  const auto it =
      std::lower_bound(unit.waits.begin(), unit.waits.end(), predecessor.worker_index,
                       [](const WorkerProgressRequirement &wait, size_t lane) { return wait.worker_index < lane; });
  if (it != unit.waits.end() && it->worker_index == predecessor.worker_index) {
    it->progress = std::max(it->progress, predecessor.progress);
  } else {
    unit.waits.insert(it, {predecessor.worker_index, predecessor.progress});
  }
}

bool IsFlatRegion(const ProgramBlock &program, uint32_t region_index) {
  if (region_index >= program.regions.size()) {
    return false;
  }
  const auto &steps = program.regions[region_index].steps;
  return std::all_of(steps.cbegin(), steps.cend(), [&](const ProgramStep &step) {
    return step.kind == ProgramStepKind::kKernel && step.kernel_index < program.kernels.size();
  });
}

bool AssignBranchUnits(const ProgramBlock &program, const std::vector<ExecTaskType> &types,
                       const std::vector<uint32_t> &base, uint32_t region,
                       std::unordered_map<uint32_t, UnitLocation> &locations,
                       std::vector<PlannedExecutionUnit> &units) {
  const auto &steps = program.regions[region].steps;
  const auto thread_num = base.size();
  auto progress = base;
  size_t next_normal_worker = 0U;
  for (size_t order = 0U; order < steps.size(); ++order) {
    const auto kernel = steps[order].kernel_index;
    const auto lane = GetKernelWorker(types[kernel], thread_num, next_normal_worker);
    if (lane >= thread_num || progress[lane] == std::numeric_limits<uint32_t>::max() ||
        !locations.emplace(kernel, UnitLocation{lane, ++progress[lane], order}).second) {
      return false;
    }
    units[order].kernel_index = kernel;
    units[order].progress = progress[lane];
  }

  return true;
}

bool BuildBranchSubPlan(const ProgramBlock &program, const std::vector<ExecTaskType> &types,
                        const std::vector<uint32_t> &base, const IfProgramInfo::Branch &branch,
                        PlannedBranchSubPlan &subplan, std::set<KernelPair> &branch_deferred) {
  if (!IsFlatRegion(program, branch.region_index)) {
    return false;
  }
  const size_t thread_num = base.size();
  subplan.selector_value = branch.selector_value;
  subplan.region_index = branch.region_index;
  subplan.workers.resize(thread_num);
  for (size_t lane = 0U; lane < thread_num; ++lane) {
    subplan.workers[lane].type = GetWorkerType(lane, thread_num);
  }
  const auto &steps = program.regions[branch.region_index].steps;
  std::unordered_map<uint32_t, UnitLocation> locations;
  std::vector<PlannedExecutionUnit> units(steps.size());
  if (!AssignBranchUnits(program, types, base, branch.region_index, locations, units)) {
    return false;
  }

  std::set<KernelPair> removed;
  for (const auto &edge : program.restored_launch_free_edges) {
    const auto launch = locations.find(edge.predecessor);
    const auto free = locations.find(edge.successor);
    if (launch != locations.end() && free != locations.end() &&
        CanRemoveLaunchFreeWait(program, types, edge, launch->second, free->second) &&
        removed.emplace(edge.predecessor, edge.successor).second) {
      SetLaunchFreeProgress(units[launch->second.order], units[free->second.order]);
    }
  }

  for (const auto &edge : program.kernel_dependencies) {
    const auto pred = locations.find(edge.predecessor);
    const auto succ = locations.find(edge.successor);
    // Multiple alternatives may write the same output chain. Only the selected
    // branch's producers can be predecessors of kernels in that branch.
    if (pred == locations.end() || succ == locations.end()) {
      continue;
    }
    if (pred->second.order >= succ->second.order) {
      return false;
    }
    if (removed.count({edge.predecessor, edge.successor}) == 0U) {
      AddWait(pred->second, succ->second, units[succ->second.order]);
    }
  }
  for (auto &unit : units) {
    subplan.workers[locations.at(unit.kernel_index).worker_index].units.emplace_back(std::move(unit));
  }
  branch_deferred.insert(removed.cbegin(), removed.cend());
  return true;
}

bool BuildBranchDispatch(const ProgramBlock &program, const std::vector<ExecTaskType> &types, const ProgramStep &step,
                         const std::vector<uint32_t> &progress, PlannedBranchDispatch &dispatch,
                         std::set<KernelPair> &branch_deferred) {
  const auto &info = step.if_info;
  if (info.has_inner_data_control_edges) {
    return false;
  }
  if (info.selector_value_type != Om2ValueType::kUInt32T || info.selector_chain_index == kInvalidProgramIndex) {
    return false;
  }
  const auto condition = GetConditionRegion(step);
  if (condition != kInvalidProgramIndex &&
      (!IsFlatRegion(program, condition) ||
       !std::all_of(program.regions[condition].steps.cbegin(), program.regions[condition].steps.cend(),
                    [&](const ProgramStep &kernel) { return types[kernel.kernel_index] == ExecTaskType::NORMAL; }))) {
    return false;
  }

  dispatch.condition_region_index = condition;
  dispatch.selector_chain_index = info.selector_chain_index;
  dispatch.selector_worker_index = GetNormalWorkerIndex(progress.size());
  auto base = progress;
  if (base[dispatch.selector_worker_index] == std::numeric_limits<uint32_t>::max()) {
    return false;
  }
  dispatch.enter_progress = ++base[dispatch.selector_worker_index];
  dispatch.exit_progress = base;
  std::set<uint32_t> selectors;
  for (const auto &branch : info.branches) {
    PlannedBranchSubPlan subplan;
    if (!selectors.insert(branch.selector_value).second ||
        !BuildBranchSubPlan(program, types, base, branch, subplan, branch_deferred)) {
      return false;
    }
    for (size_t lane = 0U; lane < base.size(); ++lane) {
      const auto &units = subplan.workers[lane].units;
      if (!units.empty()) {
        dispatch.exit_progress[lane] = std::max(dispatch.exit_progress[lane], units.back().progress);
      }
    }
    dispatch.branches.emplace_back(std::move(subplan));
  }
  for (auto &exit : dispatch.exit_progress) {
    if (exit == std::numeric_limits<uint32_t>::max()) {
      return false;
    }
    ++exit;
  }
  return !branch_deferred.empty();
}
void PruneSatisfiedWaits(PlannedExecutionUnit &unit, std::vector<uint32_t> &satisfied) {
  const auto end = std::remove_if(unit.waits.begin(), unit.waits.end(), [&satisfied](const auto &wait) {
    auto &progress = satisfied[wait.worker_index];
    if (wait.progress <= progress) {
      return true;
    }
    progress = wait.progress;
    return false;
  });
  unit.waits.erase(end, unit.waits.end());
}

void PruneTransitiveWaits(MultiThreadProgramPlan &plan) {
  for (size_t lane = 0U; lane < plan.workers.size(); ++lane) {
    std::vector<uint32_t> satisfied(plan.workers.size(), 0U);
    for (auto &unit : plan.workers[lane].units) {
      PruneSatisfiedWaits(unit, satisfied);
      if (unit.kind != ExecutionUnitKind::kBranchDispatch) {
        continue;
      }
      auto &dispatch = plan.branch_dispatches[unit.dispatch_index];
      const size_t selector = dispatch.selector_worker_index;
      if (lane != selector) {
        satisfied[selector] = std::max(satisfied[selector], dispatch.enter_progress);
      }
      // Each alternative starts with the same progress guarantees. Only waits satisfied
      // on every alternative are still guaranteed after returning to the root lane.
      std::vector<uint32_t> common(satisfied.size(), std::numeric_limits<uint32_t>::max());
      for (auto &branch : dispatch.branches) {
        auto branch_satisfied = satisfied;
        for (auto &branch_unit : branch.workers[lane].units) {
          PruneSatisfiedWaits(branch_unit, branch_satisfied);
        }
        std::transform(common.begin(), common.end(), branch_satisfied.cbegin(), common.begin(),
                       [](uint32_t a, uint32_t b) { return std::min(a, b); });
      }
      satisfied = std::move(common);
    }
  }
}
struct LegacyPlanBuilder {
  const ProgramBlock &program;
  const std::vector<ExecTaskType> &kernel_types;
  size_t thread_num;
  const ProgramRegion &root_region;
  const std::vector<ProgramStep> &steps;
  std::vector<PlannedExecutionUnit> units;
  std::vector<UnitLocation> unit_locations;
  std::unordered_map<uint32_t, KernelLocation> kernel_locations;
  std::vector<size_t> step_to_unit;
  std::vector<uint32_t> worker_progress;
  MultiThreadProgramPlan result;
  std::set<KernelPair> branch_deferred;
  size_t next_normal_worker = 0U;
  std::set<KernelPair> deferred;
  std::set<std::pair<size_t, uint32_t>> dispatch_launch_dependencies;
  ChainProducers chain_producers;
  std::set<std::pair<size_t, uint32_t>> deferred_branch_frees;
  std::set<uint32_t> upgraded_frees;

  LegacyPlanBuilder(const ProgramBlock &source, const std::vector<ExecTaskType> &types, size_t workers)
      : program(source),
        kernel_types(types),
        thread_num(workers),
        root_region(source.regions[source.root_region_index]),
        steps(root_region.steps),
        worker_progress(workers, 0U) {}

  void AddRootWait(size_t predecessor, size_t successor) {
    AddWait(unit_locations[predecessor], unit_locations[successor], units[successor]);
  }

  bool AppendKernel(const ProgramStep &step, size_t order, PlannedExecutionUnit &unit) {
    const auto kernel = step.kernel_index;
    if (kernel >= program.kernels.size() || !kernel_locations.emplace(kernel, KernelLocation{units.size()}).second) {
      return false;
    }
    const auto lane = GetKernelWorker(kernel_types[kernel], thread_num, next_normal_worker);
    if (lane >= thread_num) {
      return false;
    }
    unit.kernel_index = kernel;
    unit.progress = ++worker_progress[lane];
    unit_locations.push_back({lane, unit.progress, order});
    units.emplace_back(std::move(unit));
    return true;
  }

  bool CollectIslandKernels(const ProgramStep &step, std::vector<uint32_t> &island_kernels) {
    std::vector<uint32_t> active_regions;
    const auto condition = GetConditionRegion(step);
    if (condition != kInvalidProgramIndex &&
        !CollectRegionKernels(program, condition, island_kernels, active_regions)) {
      return false;
    }
    for (const auto &branch : step.if_info.branches) {
      if (!CollectRegionKernels(program, branch.region_index, island_kernels, active_regions)) {
        return false;
      }
    }
    return true;
  }

  void BindBranchLocations(const PlannedBranchDispatch &dispatch, size_t first_unit) {
    for (size_t b = 0U; b < dispatch.branches.size(); ++b) {
      for (size_t lane = 0U; lane < thread_num; ++lane) {
        const auto &branch_lane = dispatch.branches[b].workers[lane].units;
        for (size_t i = 0U; i < branch_lane.size(); ++i) {
          const uint32_t kernel = branch_lane[i].kernel_index;
          kernel_locations.at(kernel) = {first_unit + lane, b, i};
        }
      }
    }
  }

  void AppendDispatch(PlannedExecutionUnit &unit, PlannedBranchDispatch &dispatch,
                      const std::set<KernelPair> &dispatch_deferred, size_t order, size_t selector_lane) {
    dispatch.root_step_index = unit.root_step_index;
    unit.kind = ExecutionUnitKind::kBranchDispatch;
    unit.dispatch_index = static_cast<uint32_t>(result.branch_dispatches.size());
    for (size_t lane = 0U; lane < thread_num; ++lane) {
      unit.progress = dispatch.exit_progress[lane];
      unit_locations.push_back({lane, unit.progress, order});
      units.push_back(unit);
    }
    const size_t first_unit = step_to_unit.back();
    step_to_unit.back() += selector_lane;
    BindBranchLocations(dispatch, first_unit);
    worker_progress = dispatch.exit_progress;
    result.branch_dispatches.emplace_back(std::move(dispatch));
    result.launch_worker_index = 1U;
    branch_deferred.insert(dispatch_deferred.cbegin(), dispatch_deferred.cend());
  }

  bool AppendStructuredStep(const ProgramStep &step, size_t order, PlannedExecutionUnit &unit) {
    std::vector<uint32_t> island_kernels;
    if (!CollectIslandKernels(step, island_kernels)) {
      return false;
    }
    // Candidate construction is local, so rejected alternatives consume no root progress.
    PlannedBranchDispatch dispatch;
    std::set<KernelPair> dispatch_deferred;
    const auto selector_lane = GetNormalWorkerIndex(thread_num);
    const bool can_dispatch =
        BuildBranchDispatch(program, kernel_types, step, worker_progress, dispatch, dispatch_deferred);
    const size_t representative = units.size() + (can_dispatch ? selector_lane : 0U);
    for (const auto kernel : island_kernels) {
      if (!kernel_locations.emplace(kernel, KernelLocation{representative}).second) {
        return false;
      }
    }
    if (can_dispatch) {
      AppendDispatch(unit, dispatch, dispatch_deferred, order, selector_lane);
    } else {
      unit.kind = ExecutionUnitKind::kStructuredIsland;
      unit.progress = ++worker_progress[selector_lane];
      unit_locations.push_back({selector_lane, unit.progress, order});
      units.emplace_back(std::move(unit));
    }
    return true;
  }

  bool BuildRootUnits() {
    const bool structured = program.plan_type != ProgramPlanType::kSequential;
    for (size_t order = 0U; order < steps.size(); ++order) {
      const auto &step = steps[order];
      if ((step.kind != ProgramStepKind::kKernel) && (!structured || (step.kind != ProgramStepKind::kIf))) {
        return false;
      }
      step_to_unit.push_back(units.size());
      PlannedExecutionUnit unit;
      unit.root_step_index = static_cast<uint32_t>(order);
      if (step.kind == ProgramStepKind::kKernel) {
        if (!AppendKernel(step, order, unit)) {
          return false;
        }
      } else if (!AppendStructuredStep(step, order, unit)) {
        return false;
      }
    }
    for (uint32_t i = 0U; i < program.kernels.size(); ++i) {
      if (kernel_locations.count(i) == 0U && program.kernels[i].impl_type != KernelImplType::kEmptyImpl) {
        return false;
      }
    }
    result.workers.resize(thread_num);
    for (size_t lane = 0U; lane < thread_num; ++lane) {
      result.workers[lane].type = GetWorkerType(lane, thread_num);
    }
    return true;
  }

  void DeferLaunchFreeEdges() {
    for (const auto &edge : program.restored_launch_free_edges) {
      if (branch_deferred.count({edge.predecessor, edge.successor}) != 0U) {
        continue;
      }
      const auto launch = kernel_locations.find(edge.predecessor);
      const auto free = kernel_locations.find(edge.successor);
      if (launch == kernel_locations.end() || free == kernel_locations.end()) {
        GELOGD("[OM2] Retain Launch-to-Free wait: kernel %u or %u has no worker unit", edge.predecessor,
               edge.successor);
        continue;
      }
      auto &launch_unit = units[launch->second.root_unit_index];
      auto &free_unit = units[free->second.root_unit_index];
      const auto &launch_location = unit_locations[launch->second.root_unit_index];
      const auto &free_location = unit_locations[free->second.root_unit_index];
      // Branch-local pairs were handled above. Only remove root waits between individual
      // kernels on the memory and launch lanes.
      if (launch_unit.kind != ExecutionUnitKind::kKernel || free_unit.kind != ExecutionUnitKind::kKernel ||
          !CanRemoveLaunchFreeWait(program, kernel_types, edge, launch_location, free_location)) {
        GELOGD(
            "[OM2] Retain Launch-to-Free wait: kernel %u and %u have incompatible worker placement "
            "or order, lanes=%zu/%zu, order=%zu/%zu, task types=%u/%u",
            edge.predecessor, edge.successor, launch_location.worker_index, free_location.worker_index,
            launch_location.order, free_location.order, static_cast<uint32_t>(kernel_types[edge.predecessor]),
            static_cast<uint32_t>(kernel_types[edge.successor]));
        continue;
      }
      // Any subsequent allocation on the MEMORY lane is later than this Free.
      // Its allocator wait targets a Launch earlier in program order than this Free.
      // Both the lane sequences and their explicit waits already follow that order.
      if (deferred.emplace(edge.predecessor, edge.successor).second) {
        SetLaunchFreeProgress(launch_unit, free_unit);
        result.launch_worker_index = launch_location.worker_index;
      }
    }
    result.removed_launch_free_edges = branch_deferred.size() + deferred.size();
  }

  bool AddDataDependency(const KernelDependency &dependency) {
    if (deferred.count({dependency.predecessor, dependency.successor}) != 0U) {
      return true;
    }
    const auto predecessor_unit = kernel_locations.find(dependency.predecessor);
    const auto successor_unit = kernel_locations.find(dependency.successor);
    if (predecessor_unit == kernel_locations.end() || successor_unit == kernel_locations.end()) {
      return false;
    }
    const auto &target = successor_unit->second;
    const size_t source = predecessor_unit->second.root_unit_index;
    const auto &pred = unit_locations[source];
    const auto &succ = unit_locations[target.root_unit_index];
    if (pred.order == succ.order) {
      // A serial island orders its own kernels. In a dispatch, the condition precedes branch
      // entry and each subplan handles its own dependencies, excluding mutually exclusive branches.
      return true;
    }
    if (pred.order > succ.order) {
      return false;
    }
    auto &root_unit = units[target.root_unit_index];
    if (target.branch_index == kInvalidProgramIndex) {
      AddWait(pred, succ, root_unit);
      if (thread_num >= 3U && pred.worker_index == 1U && units[source].kind == ExecutionUnitKind::kBranchDispatch &&
          root_unit.kind == ExecutionUnitKind::kKernel &&
          kernel_types[root_unit.kernel_index] == ExecTaskType::MEMORY) {
        dispatch_launch_dependencies.emplace(source, dependency.successor);
      }
    } else {
      auto &dispatch = result.branch_dispatches[root_unit.dispatch_index];
      auto &worker = dispatch.branches[target.branch_index].workers[succ.worker_index];
      auto &branch_unit = worker.units[target.branch_unit_index];
      AddWait(pred, succ, branch_unit);
    }
    return true;
  }

  bool AddDataDependencies() {
    for (const auto &dependency : program.kernel_dependencies) {
      if (!AddDataDependency(dependency)) {
        return false;
      }
    }
    if (!result.branch_dispatches.empty()) {
      for (const auto &producer : kernel_locations) {
        for (const auto &output : program.kernels[producer.first].outputs) {
          chain_producers.emplace(output.chain_index, producer.first);
        }
      }
    }
    // A selector is read by the dispatch itself, so it has no consumer entry in kernel_dependencies.
    for (const auto &dispatch : result.branch_dispatches) {
      const size_t consumer = step_to_unit[dispatch.root_step_index];
      const auto producers = chain_producers.equal_range(dispatch.selector_chain_index);
      for (auto it = producers.first; it != producers.second; ++it) {
        const size_t predecessor = kernel_locations.at(it->second).root_unit_index;
        if (unit_locations[predecessor].order < unit_locations[consumer].order) {
          AddRootWait(predecessor, consumer);
        }
      }
    }
    return true;
  }

  std::vector<bool> DeviceOrderSuccessors() const {
    std::vector<bool> device_order_successor(result.branch_dispatches.size(), false);
    if (thread_num >= 3U) {
      for (size_t i = 0U; i < result.branch_dispatches.size(); ++i) {
        device_order_successor[i] = IsDeviceOrderSuccessor(result.branch_dispatches[i], program, kernel_types,
                                                           chain_producers, kernel_locations, unit_locations);
      }
    }
    return device_order_successor;
  }

  bool CanRelaxControl(const PlannedExecutionUnit &pred_unit, const PlannedExecutionUnit &succ_unit,
                       const std::vector<bool> &device_order_successor) const {
    // The device order relaxation assumes a launch kernel only submits asynchronous work. A custom kernel
    // declared as launch only selects its worker lane, so the control dependency from it is kept.
    const bool launch_predecessor = pred_unit.kind == ExecutionUnitKind::kKernel &&
                                    kernel_types[pred_unit.kernel_index] == ExecTaskType::LAUNCH &&
                                    !program.kernels[pred_unit.kernel_index].is_custom_kernel;
    const bool device_order_branch =
        succ_unit.kind == ExecutionUnitKind::kBranchDispatch && device_order_successor[succ_unit.dispatch_index];
    bool relax_device_order = device_order_branch && launch_predecessor;
    if (device_order_branch && pred_unit.kind == ExecutionUnitKind::kBranchDispatch) {
      // Device order would skip waits on both the MEMORY and LAUNCH workers.
      const auto &dispatch = result.branch_dispatches[pred_unit.dispatch_index];
      relax_device_order = !BranchWorkerHoldsCustomKernel(dispatch, program, 0U) &&
                           !BranchWorkerHoldsCustomKernel(dispatch, program, 1U);
    }
    return relax_device_order;
  }

  bool TryDeferBranchFree(size_t source, size_t successor, size_t lane, uint32_t successor_step,
                          const PlannedBranchDispatch &dispatch) {
    auto &succ_unit = units[successor];
    if (thread_num >= 3U && lane == 1U && succ_unit.kind == ExecutionUnitKind::kKernel &&
        kernel_types[succ_unit.kernel_index] == ExecTaskType::MEMORY) {
      const auto &free = program.kernels[succ_unit.kernel_index];
      const bool upgrade = HasHoldAddrVariant(free.kernel_type);
      if ((upgrade || IsHoldAddrFree(free.kernel_type)) &&
          dispatch_launch_dependencies.count({source, succ_unit.kernel_index}) == 0U &&
          HasDeviceMemoryProducers(free, successor_step, program, kernel_types, chain_producers, kernel_locations,
                                   unit_locations) &&
          !BranchWorkerHoldsCustomKernel(dispatch, program, lane)) {
        SetLaunchFreeProgress(units[source], succ_unit);
        result.launch_worker_index = lane;
        deferred_branch_frees.emplace(source, succ_unit.kernel_index);
        if (upgrade) {
          upgraded_frees.insert(succ_unit.kernel_index);
        }
        return true;
      }
    }
    return false;
  }

  void AddDispatchControlWaits(size_t predecessor, size_t successor, uint32_t successor_step, bool relax_device_order) {
    const auto &pred_unit = units[predecessor];
    const auto &dispatch = result.branch_dispatches[pred_unit.dispatch_index];
    const size_t first_unit = predecessor - dispatch.selector_worker_index;
    for (size_t lane = 0U; lane < thread_num; ++lane) {
      if (relax_device_order && lane < 2U) {
        continue;
      }
      if (lane != dispatch.selector_worker_index &&
          std::none_of(dispatch.branches.begin(), dispatch.branches.end(),
                       [lane](const PlannedBranchSubPlan &branch) { return !branch.workers[lane].units.empty(); })) {
        continue;
      }
      const size_t source = first_unit + lane;
      if (!TryDeferBranchFree(source, successor, lane, successor_step, dispatch)) {
        AddRootWait(source, successor);
      }
    }
  }

  bool AddControlDependency(const RegionStepDependency &edge, const std::vector<bool> &device_order_successor) {
    if (edge.successor_step >= steps.size() || edge.predecessor_step >= edge.successor_step) {
      return false;
    }
    const size_t predecessor = step_to_unit[edge.predecessor_step];
    const size_t successor = step_to_unit[edge.successor_step];
    const auto &pred_unit = units[predecessor];
    auto &succ_unit = units[successor];
    const bool relax_device_order = CanRelaxControl(pred_unit, succ_unit, device_order_successor);
    const bool launch_predecessor = pred_unit.kind == ExecutionUnitKind::kKernel &&
                                    kernel_types[pred_unit.kernel_index] == ExecTaskType::LAUNCH &&
                                    !program.kernels[pred_unit.kernel_index].is_custom_kernel;
    if (relax_device_order && launch_predecessor) {
      return true;
    }
    if (pred_unit.kind == ExecutionUnitKind::kBranchDispatch) {
      AddDispatchControlWaits(predecessor, successor, edge.successor_step, relax_device_order);
    } else if (pred_unit.kind != ExecutionUnitKind::kKernel || succ_unit.kind != ExecutionUnitKind::kKernel ||
               deferred.count({pred_unit.kernel_index, succ_unit.kernel_index}) == 0U) {
      AddRootWait(predecessor, successor);
    }
    return true;
  }

  bool AddControlDependencies() {
    const auto device_order_successor = DeviceOrderSuccessors();
    for (const auto &edge : root_region.step_control_dependencies) {
      if (!AddControlDependency(edge, device_order_successor)) {
        return false;
      }
    }
    result.deferred_branch_free_edges = deferred_branch_frees.size();
    result.upgraded_hold_addr_free_kernels.assign(upgraded_frees.begin(), upgraded_frees.end());
    return true;
  }

  void AddIslandWaits() {
    for (size_t island_index = 0U; island_index < units.size(); ++island_index) {
      if (units[island_index].kind != ExecutionUnitKind::kStructuredIsland) {
        continue;
      }
      for (size_t unit_index = 0U; unit_index < units.size(); ++unit_index) {
        const auto order = unit_locations[unit_index].order;
        if (order < unit_locations[island_index].order) {
          AddRootWait(unit_index, island_index);
        } else if (order > unit_locations[island_index].order && unit_index == step_to_unit[order]) {
          // Non-selector lanes already wait at dispatch entry.
          AddRootWait(island_index, unit_index);
        }
      }
    }
  }

  bool Build(MultiThreadProgramPlan &plan) {
    if (!BuildRootUnits()) {
      return false;
    }
    DeferLaunchFreeEdges();
    if (!AddDataDependencies() || !AddControlDependencies()) {
      return false;
    }
    AddIslandWaits();
    for (size_t unit_index = 0U; unit_index < units.size(); ++unit_index) {
      result.workers[unit_locations[unit_index].worker_index].units.emplace_back(std::move(units[unit_index]));
    }
    PruneTransitiveWaits(result);
    plan = std::move(result);
    return true;
  }
};
}  // namespace

bool BuildMultiThreadProgramPlan(const ProgramBlock &program, const std::vector<ExecTaskType> &kernel_types,
                                 size_t thread_num, MultiThreadProgramPlan &plan) {
  plan = {};
  if ((thread_num < 2U) ||
      ((program.plan_type != ProgramPlanType::kSequential) &&
       (program.plan_type != ProgramPlanType::kStructuredTopological) &&
       (program.plan_type != ProgramPlanType::kStructuredTopologicalPriority)) ||
      (program.root_region_index >= program.regions.size()) || (kernel_types.size() != program.kernels.size())) {
    return false;
  }

  LegacyPlanBuilder builder(program, kernel_types, thread_num);
  return builder.Build(plan);
}
}  // namespace om2
}  // namespace gert
