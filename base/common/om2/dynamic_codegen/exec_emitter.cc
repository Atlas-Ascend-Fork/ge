/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/exec_emitter.h"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include "common/om2/dynamic_codegen/plan_emitter.h"
#include "framework/common/debug/ge_log.h"

namespace gert {
namespace om2 {
namespace codegen_detail {
// Fused step role for the ops/sequence emitters: 1 = group start (emit one fused row),
// 0 = group member (skip, already covered by the fused row), -1 = not fused.
int FusedStepRole(const DynamicProgramModel &program_model, const uint32_t region_index, const size_t step_index,
                  const FusedGroupInfo **out_group = nullptr) {
  for (const auto &group : program_model.main_fused_groups) {
    if ((group.region_index != region_index) || (step_index < group.step_begin) || (step_index >= group.step_end)) {
      continue;
    }
    const bool is_start = (step_index == group.step_begin);
    if (is_start && (out_group != nullptr)) {
      *out_group = &group;
    }
    return is_start ? 1 : 0;
  }
  return -1;
}

bool AppendDirectRun(const DynamicProgramModel &model, uint32_t region_index, size_t begin, size_t end,
                     const std::string &name, DirectMainRuns &runs) {
  const auto &steps = model.main_regions[region_index].steps;
  std::ostringstream ops;
  std::ostringstream sequence;
  size_t count = 0U;
  for (size_t i = begin; i < end; ++i) {
    const auto &step = steps[i];
    if ((step.kind != ProgramStepKind::kKernel) || (step.kernel_index >= model.main.size())) {
      return false;
    }
    const FusedGroupInfo *group = nullptr;
    if (FusedStepRole(model, region_index, i, &group) == 0) {
      continue;
    }
    const auto impl = model.main[step.kernel_index].impl_type;
    if (impl == KernelImplType::kEmptyImpl) {
      continue;
    }
    if (count != 0U && count % 8U == 0U) {
      ops << "\n  ";
      sequence << "\n  ";
    }
    ++count;
    ops << (group != nullptr || impl == KernelImplType::kCodegenImpl ? "1U," : "0U,");
    const auto dispatch = group == nullptr ? step.kernel_index : group->fused_dispatch_index;
    if (group != nullptr || impl == KernelImplType::kCodegenImpl) {
      const auto direct_impl = model.direct_impl_indices.find(dispatch);
      if (direct_impl == model.direct_impl_indices.end()) {
        return false;
      }
      sequence << direct_impl->second << "U,";
    } else {
      sequence << dispatch << "U,";
    }
  }
  if (count == 0U) {
    runs.names.emplace_back();
    return true;
  }
  const auto prefix = count > 8U ? "\n  " : "";
  const auto suffix = count > 8U ? "\n" : "";
  runs.tables << "constexpr uint8_t " << name << "Ops[] = {" << prefix << ops.str() << suffix << "};\n"
              << "constexpr uint32_t " << name << "[] = {" << prefix << sequence.str() << suffix << "};\n";
  runs.names.push_back(name);
  return true;
}

bool EmitRegionRunCalls(const DynamicProgramModel &program_model, const uint32_t region_index, const size_t indent,
                        std::unordered_set<uint32_t> &active_regions, std::ostringstream &calls,
                        DirectMainRuns *direct_runs = nullptr);

bool EmitIfRunCalls(const DynamicProgramModel &program_model, const ProgramStep &step, const size_t indent,
                    std::unordered_set<uint32_t> &active_regions, std::ostringstream &calls,
                    DirectMainRuns *direct_runs = nullptr) {
  if ((step.if_info.selector_chain_index >= program_model.graph_chain_count) ||
      (step.if_info.selector_value_type != Om2ValueType::kUInt32T)) {
    return false;
  }
  const std::string current_indent(indent, ' ');
  const auto condition_region_index = (step.condition_region_index != kInvalidProgramIndex)
                                          ? step.condition_region_index
                                          : step.if_info.condition_region_index;
  if (condition_region_index != kInvalidProgramIndex) {
    if (!EmitRegionRunCalls(program_model, condition_region_index, indent, active_regions, calls, direct_runs)) {
      return false;
    }
  }
  calls << current_indent << "switch (chains_[" << step.if_info.selector_chain_index << "U].GetValue<uint32_t>()) {\n";
  std::unordered_set<uint32_t> selector_values;
  for (const auto &branch : step.if_info.branches) {
    if (!selector_values.insert(branch.selector_value).second) {
      return false;
    }
    calls << current_indent << "  case " << branch.selector_value << "U:\n";
    if (!EmitRegionRunCalls(program_model, branch.region_index, indent + 4U, active_regions, calls, direct_runs)) {
      return false;
    }
    calls << current_indent << "    break;\n";
  }
  calls << current_indent << "  default:\n" << current_indent << "    return kFailed;\n" << current_indent << "}\n";
  return true;
}

namespace {
bool EmitRegionKernelOps(const DynamicProgramModel &program_model, uint32_t local_region_index, size_t run_begin,
                         size_t run_end, std::ostringstream &calls) {
  const auto &steps = program_model.main_regions[local_region_index].steps;
  bool ops_first = true;
  for (size_t index = run_begin; index < run_end; ++index) {
    const auto &step = steps[index];
    if ((step.kind != ProgramStepKind::kKernel) || (step.kernel_index >= program_model.main.size())) {
      return false;
    }
    const FusedGroupInfo *group = nullptr;
    if (FusedStepRole(program_model, local_region_index, index, &group) == 0) {
      continue;  // fused member: covered by the fused row emitted at the group start
    }
    if (!ops_first) {
      calls << ", ";
    }
    ops_first = false;
    if (group != nullptr) {
      calls << "1U";
      continue;
    }
    const auto &kernel = program_model.main[step.kernel_index];
    calls << ((kernel.impl_type == KernelImplType::kCodegenImpl)
                  ? "1U"
                  : ((kernel.impl_type == KernelImplType::kEmptyImpl) ? "2U" : "0U"));
  }
  return true;
}

bool EmitRegionKernelRun(const DynamicProgramModel &program_model, const uint32_t local_region_index,
                         const size_t run_begin, const size_t run_end, const std::string &current_indent,
                         std::ostringstream &calls, DirectMainRuns *direct_runs) {
  const auto &steps = program_model.main_regions[local_region_index].steps;
  if (run_end <= run_begin) {
    return true;
  }
  const std::string ops_name =
      "kMainRunR" + std::to_string(local_region_index) + "_" + std::to_string(run_begin) + "Ops";
  const std::string seq_name = "kMainRunR" + std::to_string(local_region_index) + "_" + std::to_string(run_begin);
  if (direct_runs != nullptr) {
    const auto run_id = direct_runs->names.size();
    if (!AppendDirectRun(program_model, local_region_index, run_begin, run_end, seq_name + "_" + std::to_string(run_id),
                         *direct_runs)) {
      return false;
    }
    calls << current_indent << "OM2_ASSERT_SUCCESS(RunMainDirectSteps(main_run_slices_[" << run_id
          << "U].offset, main_run_slices_[" << run_id << "U].count));\n";
    return true;
  }
  calls << current_indent << "static constexpr uint8_t " << ops_name << "[] = {";
  if (!EmitRegionKernelOps(program_model, local_region_index, run_begin, run_end, calls)) {
    return false;
  }
  calls << "};\n" << current_indent << "static constexpr uint32_t " << seq_name << "[] = {";
  bool seq_first = true;
  for (size_t index = run_begin; index < run_end; ++index) {
    const FusedGroupInfo *group = nullptr;
    const int role = FusedStepRole(program_model, local_region_index, index, &group);
    if (role == 0) {
      continue;
    }
    if (!seq_first) {
      calls << ", ";
    }
    seq_first = false;
    calls << ((role == 1) ? group->fused_dispatch_index : steps[index].kernel_index) << "U";
  }
  calls << "};\n"
        << current_indent << "OM2_ASSERT_SUCCESS(RunKernelSequence(kMainKernelPhase, " << ops_name << ", " << seq_name
        << ", ArraySize(" << seq_name << ")));\n";
  return true;
}

}  // namespace

bool EmitRegionRunCalls(const DynamicProgramModel &program_model, const uint32_t region_index, const size_t indent,
                        std::unordered_set<uint32_t> &active_regions, std::ostringstream &calls,
                        DirectMainRuns *direct_runs) {
  if ((region_index >= program_model.main_regions.size()) || !active_regions.insert(region_index).second) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] invalid or recursive region index %u (region count %zu)", region_index,
           program_model.main_regions.size());
    return false;
  }
  const auto &region = program_model.main_regions[region_index];
  const std::string current_indent(indent, ' ');
  size_t run_begin = 0U;
  bool in_run = false;
  for (size_t step_index = 0U; step_index < region.steps.size(); ++step_index) {
    const auto &step = region.steps[step_index];
    if (step.kind == ProgramStepKind::kKernel) {
      if (step.kernel_index >= program_model.main.size()) {
        GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] region %u step %zu has invalid kernel index %u (kernel count %zu)",
               region_index, step_index, step.kernel_index, program_model.main.size());
        return false;
      }
      if (!in_run) {
        run_begin = step_index;
        in_run = true;
      }
      continue;
    }
    if (in_run) {
      if (!EmitRegionKernelRun(program_model, region_index, run_begin, step_index, current_indent, calls,
                               direct_runs)) {
        return false;
      }
      in_run = false;
    }
    if (step.kind != ProgramStepKind::kIf) {
      return false;
    }
    if (!EmitIfRunCalls(program_model, step, indent, active_regions, calls, direct_runs)) {
      return false;
    }
  }
  if (in_run) {
    if (!EmitRegionKernelRun(program_model, region_index, run_begin, region.steps.size(), current_indent, calls,
                             direct_runs)) {
      return false;
    }
  }
  active_regions.erase(region_index);
  return true;
}

bool EmitSequentialMainCalls(const DynamicProgramModel &model, DirectMainRuns &runs, std::string &output) {
  if (model.main_root_region_index >= model.main_regions.size()) {
    return false;
  }
  const auto &steps = model.main_regions[model.main_root_region_index].steps;
  if (!steps.empty() &&
      !AppendDirectRun(model, model.main_root_region_index, 0U, steps.size(), "kMainSequence", runs)) {
    return false;
  }
  output = "    OM2_ASSERT_SUCCESS(RunMainDirectSteps(0U, main_direct_steps_.size()));\n";
  return true;
}

bool EmitStructuredMainCalls(const DynamicProgramModel &program_model, DirectMainRuns &runs, std::string &output) {
  std::ostringstream calls;
  std::unordered_set<uint32_t> active_regions;
  if (!EmitRegionRunCalls(program_model, program_model.main_root_region_index, 4U, active_regions, calls, &runs)) {
    GELOGE(ge::GRAPH_FAILED, "[OM2][ProgramBody] failed structured main root region %u",
           program_model.main_root_region_index);
    return false;
  }
  output = calls.str();
  return true;
}

bool EmitMainProgramCalls(const DynamicProgramModel &program_model, DirectMainRuns &runs, std::string &output) {
  switch (program_model.main_plan_type) {
    case ProgramPlanType::kSequential:
      return EmitSequentialMainCalls(program_model, runs, output);
    case ProgramPlanType::kStructuredTopological:
    case ProgramPlanType::kStructuredTopologicalPriority:
      return EmitStructuredMainCalls(program_model, runs, output);
  }
  return false;
}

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

std::string EmitDirectImpls(const DynamicProgramModel &model) {
  std::ostringstream entries;
  const auto append = [&](uint32_t dispatch, uint32_t call) {
    const auto &binding = model.exec_calls[call];
    entries << "    {" << dispatch << "U, " << binding.arg_offset << "U, &" << model.shared_bodies[binding.body].symbol
            << "},  // " << EscapeForStringLiteral(binding.node_name) << ".\n";
  };
  for (size_t i = 0U; i < model.main.size(); ++i) {
    if (model.main[i].impl_type == KernelImplType::kCodegenImpl &&
        model.main_fused_member_kernels.count(static_cast<uint32_t>(i)) == 0U) {
      append(static_cast<uint32_t>(i), model.main[i].exec_call_index);
    }
  }
  for (const auto &group : model.main_fused_groups) {
    append(group.fused_dispatch_index, group.exec_call_index);
  }
  return "  static constexpr std::array<DirectImplDef, " + std::to_string(model.direct_impl_indices.size()) +
         "U> kMainDirectImpls{{\n" + entries.str() + "  }};\n";
}

namespace {
struct KernelImplPhase {
  const char *phase_expr;
  const std::vector<DynamicKernelCodegenInfo> *kernels;
};

std::vector<size_t> CollectKernelImplIndexes(const DynamicProgramModel &program_model, const KernelImplPhase &phase) {
  std::vector<size_t> indexes;
  for (size_t index = 0U; index < phase.kernels->size(); ++index) {
    const auto &kernel = (*phase.kernels)[index];
    if (kernel.impl_type != KernelImplType::kCodegenImpl) {
      continue;
    }
    if ((phase.kernels == &program_model.main) &&
        (program_model.main_fused_member_kernels.count(static_cast<uint32_t>(index)) != 0U)) {
      continue;  // fused member: emitted once inside its fused function only
    }
    indexes.push_back(index);
  }
  return indexes;
}

void EmitKernelImplDispatch(const DynamicProgramModel &program_model, const KernelImplPhase *phases,
                            const std::vector<std::vector<size_t>> &impl_indexes, std::ostream &out) {
  out << "  aclError RunKernelImplDispatch(const uint32_t phase, const uint32_t kernel_index) {\n";
  for (size_t phase_index = 0U; phase_index < 3U; ++phase_index) {
    if ((phase_index == 1U) && !program_model.main_multithread_enabled) {
      continue;
    }
    const bool phase_has_fused = (phase_index == 1U) && !program_model.main_fused_groups.empty();
    if (impl_indexes[phase_index].empty() && !phase_has_fused) {
      continue;
    }
    out << "    if (phase == " << phases[phase_index].phase_expr << ") {\n"
        << "      switch (kernel_index) {\n";
    const auto emit_case = [&](uint32_t index, uint32_t call_index) {
      const auto &call = program_model.exec_calls[call_index];
      out << "        case " << index << "U:\n"
          << "          return FinishBoundOp(&bound_args_[" << call.arg_offset << "U], "
          << program_model.shared_bodies[call.body].symbol << "(reinterpret_cast<gert::KernelContext *>(&bound_args_["
          << call.arg_offset << "U])));\n";
    };
    for (const size_t index : impl_indexes[phase_index]) {
      emit_case(static_cast<uint32_t>(index), (*phases[phase_index].kernels)[index].exec_call_index);
    }
    if (phase_has_fused) {
      for (const auto &group : program_model.main_fused_groups) {
        emit_case(group.fused_dispatch_index, group.exec_call_index);
      }
    }
    out << "        default:\n"
        << "          break;\n"
        << "      }\n"
        << "    }\n";
  }
  out << "    return kFailed;\n"
      << "  }\n\n";
}

}  // namespace

std::string EmitKernelImplSupport(const DynamicProgramModel &program_model) {
  const KernelImplPhase phases[] = {
      {"kInitKernelPhase", &program_model.init},
      {"kMainKernelPhase", &program_model.main},
      {"kDeInitKernelPhase", &program_model.deinit},
  };
  std::vector<std::vector<size_t>> impl_indexes;
  std::ostringstream out;
  bool has_any = program_model.main_multithread_enabled && !program_model.main_fused_groups.empty();
  for (const auto &phase : phases) {
    auto indexes = phase.kernels == &program_model.main && !program_model.main_multithread_enabled
                       ? std::vector<size_t>{}
                       : CollectKernelImplIndexes(program_model, phase);
    has_any = has_any || !indexes.empty();
    impl_indexes.push_back(std::move(indexes));
  }
  if (!has_any) {
    return {};
  }
  EmitKernelImplDispatch(program_model, phases, impl_indexes, out);
  return out.str();
}

namespace {
struct FusionChainUses {
  std::unordered_map<uint32_t, uint32_t> producer;
  std::unordered_map<uint32_t, uint32_t> consumer;
  std::set<uint32_t> excluded;

  bool IsLocalizable(uint32_t chain) const {
    return excluded.count(chain) == 0U && producer.count(chain) != 0U && producer.at(chain) == 1U &&
           consumer.count(chain) != 0U && consumer.at(chain) == 1U;
  }
};

FusionChainUses CollectFusionChainUses(const DynamicProgramModel &model) {
  FusionChainUses uses;
  for (const auto &chain : model.chains) {
    if (chain.source_kind != ChainSourceKind::kKernelOutput) {
      uses.excluded.insert(chain.index);  // covers model I/O, constants, runtime bindings
    }
  }
  // Codegen-created output objects live on global chains_[]; a local Chain would strand them.
  for (const auto *phase : {&model.init, &model.main, &model.deinit}) {
    for (const auto &kernel : *phase) {
      for (const auto &input : kernel.inputs) {
        ++uses.consumer[input];
      }
      for (const auto &output : kernel.outputs) {
        ++uses.producer[output];
        if (kernel.output_policy == OutputCreatePolicy::kCodegenImpl) {
          uses.excluded.insert(output);
        }
      }
    }
  }
  for (const auto &region : model.main_regions) {
    for (const auto &step : region.steps) {
      if (step.kind == ProgramStepKind::kIf) {
        uses.excluded.insert(step.if_info.selector_chain_index);
      }
    }
  }
  return uses;
}

bool LinkAdjacentKernelChains(const DynamicKernelCodegenInfo &producer, const DynamicKernelCodegenInfo &consumer,
                              const FusionChainUses &uses, std::set<uint32_t> &localized) {
  if (producer.impl_type != KernelImplType::kCodegenImpl || consumer.impl_type != KernelImplType::kCodegenImpl) {
    return false;
  }
  bool linked = false;
  for (const auto &output : producer.outputs) {
    if (!uses.IsLocalizable(output)) {
      continue;
    }
    for (const auto &input : consumer.inputs) {
      if (input == output) {
        localized.insert(output);
        linked = true;
      }
    }
  }
  return linked;
}

std::set<uint32_t> CollectSequentialIfRegions(const DynamicProgramModel &model) {
  // Under MultiThread the root region's flat kernel runs are consumed by the worker schedule
  // table, so region-based fusion there would race with MT-based fusion; only If sub-regions
  // (executed sequentially inside islands) keep the region-based form.
  std::set<uint32_t> if_sub_regions;
  for (const auto &region : model.main_regions) {
    for (const auto &step : region.steps) {
      if (step.kind != ProgramStepKind::kIf) {
        continue;
      }
      const auto condition_region = (step.condition_region_index != kInvalidProgramIndex)
                                        ? step.condition_region_index
                                        : step.if_info.condition_region_index;
      if (condition_region != kInvalidProgramIndex) {
        if_sub_regions.insert(condition_region);
      }
      for (const auto &branch : step.if_info.branches) {
        if_sub_regions.insert(branch.region_index);
      }
    }
  }
  for (const auto &dispatch : model.main_multithread_plan.branch_dispatches) {
    if_sub_regions.erase(dispatch.condition_region_index);
    for (const auto &branch : dispatch.branches) {
      if_sub_regions.erase(branch.region_index);
    }
  }
  return if_sub_regions;
}

void AnalyzeIslandFusableGroups(const DynamicProgramModel &model, const FusionChainUses &uses,
                                const std::set<uint32_t> &if_sub_regions, std::vector<FusedGroupInfo> &groups) {
  for (uint32_t region_index = 0U; region_index < model.main_regions.size(); ++region_index) {
    if (if_sub_regions.count(region_index) == 0U) {
      continue;
    }
    const auto &region = model.main_regions[region_index];
    size_t run_begin = 0U;
    auto flush_run = [&model, region_index, &groups, &uses](const size_t begin, const size_t end) {
      if (end - begin < 2U) {
        return;
      }
      const auto &region = model.main_regions[region_index];
      // MT islands keep the linked-chain rule.
      size_t group_begin = begin;
      while (group_begin < end) {
        size_t group_end = group_begin + 1U;
        std::set<uint32_t> localized;
        while (group_end < end) {
          const auto &producer = model.main[region.steps[group_end - 1U].kernel_index];
          const auto &consumer = model.main[region.steps[group_end].kernel_index];
          const bool linked = LinkAdjacentKernelChains(producer, consumer, uses, localized);
          if (!linked) {
            break;
          }
          ++group_end;
        }
        if (group_end - group_begin >= 2U) {
          FusedGroupInfo group;
          group.region_index = region_index;
          group.step_begin = group_begin;
          group.step_end = group_end;
          group.localized_chains = std::move(localized);
          groups.push_back(std::move(group));
        }
        group_begin = group_end;
      }
    };
    size_t step = 0U;
    while (step < region.steps.size()) {
      if (region.steps[step].kind != ProgramStepKind::kKernel) {
        flush_run(run_begin, step);
        run_begin = step + 1U;
      }
      ++step;
    }
    flush_run(run_begin, region.steps.size());
  }
}

bool CoversWorkerWaits(const PlannedExecutionUnit &head, const PlannedExecutionUnit &consumer) {
  return std::all_of(consumer.waits.cbegin(), consumer.waits.cend(), [&](const WorkerProgressRequirement &required) {
    return std::any_of(head.waits.cbegin(), head.waits.cend(), [&](const WorkerProgressRequirement &wait) {
      return wait.worker_index == required.worker_index && wait.progress >= required.progress;
    });
  });
}

void AnalyzeWorkerFusableGroups(const DynamicProgramModel &model, const FusionChainUses &uses,
                                std::vector<FusedGroupInfo> &groups) {
  if (model.main_multithread_enabled) {
    // MT fusion works on the scheduled worker units: consecutive own-kernel units on one lane
    // can fuse only when no intermediate progress is observed by another lane (a fused unit
    // publishes only its last member's progress, so any wait on an earlier member would hang).
    for (size_t worker_index = 0U; worker_index < model.main_multithread_plan.workers.size(); ++worker_index) {
      const auto &units = model.main_multithread_plan.workers[worker_index].units;
      size_t group_begin = 0U;
      while (group_begin < units.size()) {
        size_t group_end = group_begin + 1U;
        std::set<uint32_t> localized;
        while (group_end < units.size()) {
          const auto &producer_unit = units[group_end - 1U];
          const auto &consumer_unit = units[group_end];
          if (producer_unit.required_launch_progress != 0U ||
              model.observed_progress.count({worker_index, producer_unit.progress}) != 0U) {
            break;  // intermediate progress and submission-wait updates must stay observable
          }
          // The submission wait proof relies on cross-lane waits pointing forward in
          // program order. A fused row must not hoist a new wait ahead of its first member.
          if (model.main_multithread_plan.RequiresSubmissionWait() &&
              !CoversWorkerWaits(units[group_begin], consumer_unit)) {
            break;
          }
          bool linked = false;
          if ((producer_unit.kind == ExecutionUnitKind::kKernel) &&
              (consumer_unit.kind == ExecutionUnitKind::kKernel)) {
            const auto &producer = model.main[producer_unit.kernel_index];
            const auto &consumer = model.main[consumer_unit.kernel_index];
            linked = LinkAdjacentKernelChains(producer, consumer, uses, localized);
          }
          if (!linked) {
            break;
          }
          ++group_end;
        }
        if (group_end - group_begin >= 2U) {
          FusedGroupInfo group;
          group.from_multithread = true;
          group.worker_index = worker_index;
          group.unit_begin = group_begin;
          group.unit_end = group_end;
          group.localized_chains = std::move(localized);
          groups.push_back(std::move(group));
        }
        group_begin = group_end;
      }
    }
  }
}

void CollectFusedGroupMembers(const DynamicProgramModel &model, FusedGroupInfo &group) {
  auto &kernel_indexes = group.kernel_indexes;
  if (group.from_multithread) {
    const auto &units = model.main_multithread_plan.workers[group.worker_index].units;
    for (size_t unit = group.unit_begin; unit < group.unit_end; ++unit) {
      kernel_indexes.push_back(units[unit].kernel_index);
    }
    group.group_name = "main_fused_w" + std::to_string(group.worker_index) + "_u" + std::to_string(group.unit_begin);
  } else {
    const auto &region = model.main_regions[group.region_index];
    for (size_t step = group.step_begin; step < group.step_end; ++step) {
      const auto index = region.steps[step].kernel_index;
      if (model.main[index].impl_type != KernelImplType::kEmptyImpl) {
        kernel_indexes.push_back(index);
      }
    }
    group.group_name = "main_fused_r" + std::to_string(group.region_index) + "_s" + std::to_string(group.step_begin);
  }
}

}  // namespace

// MT retains its lane/progress-based fusion rules independently of the serial plan.
std::vector<FusedGroupInfo> AnalyzeMultithreadFusableGroups(const DynamicProgramModel &model) {
  std::vector<FusedGroupInfo> groups;
  const auto uses = CollectFusionChainUses(model);
  const auto if_sub_regions = CollectSequentialIfRegions(model);
  AnalyzeIslandFusableGroups(model, uses, if_sub_regions, groups);
  AnalyzeWorkerFusableGroups(model, uses, groups);
  return groups;
}

std::vector<FusedGroupInfo> AnalyzeFusableGroups(const DynamicProgramModel &model) {
  std::vector<FusedGroupInfo> groups;
  if (model.main_regions.empty()) {
    return groups;
  }
  if (model.main_multithread_enabled) {
    groups = AnalyzeMultithreadFusableGroups(model);
  } else {
    for (const auto &plan : model.serial_fused_groups) {
      FusedGroupInfo group;
      group.region_index = plan.region_index;
      group.step_begin = plan.step_begin;
      group.step_end = plan.step_end;
      group.localized_chains.insert(plan.localized_chains.begin(), plan.localized_chains.end());
      groups.push_back(std::move(group));
    }
  }

  std::vector<FusedGroupInfo> valid_groups;
  for (auto &group : groups) {
    CollectFusedGroupMembers(model, group);
    const auto &kernel_indexes = group.kernel_indexes;
    const bool shared = std::all_of(kernel_indexes.begin(), kernel_indexes.end(), [&model](uint32_t index) {
      const auto &kernel = model.main[index];
      return IsValidKernelDesc(kernel.description) && kernel.description.fusable &&
             kernel.description.return_policy != KernelReturnPolicy::kForward;
    });
    if (!shared) {
      continue;
    }
    valid_groups.push_back(std::move(group));
  }
  for (size_t index = 0U; index < valid_groups.size(); ++index) {
    valid_groups[index].fused_dispatch_index = kFusedDispatchBase + static_cast<uint32_t>(index);
  }
  return valid_groups;
}

void CollectFusedMemberKernels(const std::vector<FusedGroupInfo> &groups, const DynamicProgramModel &model,
                               std::set<uint32_t> &members) {
  std::vector<size_t> total(model.main.size(), 0U);
  std::vector<size_t> fused(model.main.size(), 0U);
  for (uint32_t region = 0U; region < model.main_regions.size(); ++region) {
    if (model.main_multithread_enabled && region == model.main_root_region_index) {
      continue;
    }
    for (const auto &step : model.main_regions[region].steps) {
      if (step.kind == ProgramStepKind::kKernel && step.kernel_index < total.size()) {
        ++total[step.kernel_index];
      }
    }
  }
  const auto count_workers = [&total](const std::vector<StaticWorkerPlan> &workers) {
    for (const auto &worker : workers) {
      for (const auto &unit : worker.units) {
        if (unit.kind == ExecutionUnitKind::kKernel && unit.kernel_index < total.size()) {
          ++total[unit.kernel_index];
        }
      }
    }
  };
  count_workers(model.main_multithread_plan.workers);
  for (const auto &dispatch : model.main_multithread_plan.branch_dispatches) {
    for (const auto &branch : dispatch.branches) {
      count_workers(branch.workers);
    }
  }
  for (const auto &group : groups) {
    for (const auto index : group.kernel_indexes) {
      ++fused[index];
    }
  }
  members.clear();
  for (uint32_t index = 0U; index < total.size(); ++index) {
    if (total[index] > 0U && total[index] == fused[index]) {
      members.insert(index);
    }
  }
}

bool EmitBranchDispatch(const DynamicProgramModel &model, const PlannedBranchDispatch &dispatch, size_t dispatch_index,
                        size_t offset_base, std::ostringstream &methods) {
  if (dispatch.selector_chain_index >= model.graph_chain_count) {
    return false;
  }
  methods << "  aclError RunMainBranchDispatch" << dispatch_index << "(size_t worker_lane) {\n"
          << "    if (worker_lane == " << dispatch.selector_worker_index << "U) {\n";
  if (dispatch.condition_region_index != kInvalidProgramIndex) {
    std::unordered_set<uint32_t> active_regions;
    if (!EmitRegionRunCalls(model, dispatch.condition_region_index, 6U, active_regions, methods)) {
      return false;
    }
  }
  methods << "      switch (chains_[" << dispatch.selector_chain_index << "U].GetValue<uint32_t>()) {\n";
  for (size_t b = 0U; b < dispatch.branches.size(); ++b) {
    methods << "        case " << dispatch.branches[b].selector_value << "U: selected_branch_[" << dispatch_index
            << "U] = " << b << "U; break;\n";
  }
  methods << "        default: return kFailed;\n"
          << "      }\n"
          << "      worker_progress_[worker_lane].value.store(" << dispatch.enter_progress
          << "U, std::memory_order_release);\n"
          << "    } else {\n"
          << "      const auto ret = WaitLaneProgress(" << dispatch.selector_worker_index << "U, "
          << dispatch.enter_progress << "U, (1U << 31) | " << dispatch_index << "U);\n"
          << "      if (ret != kOk) { return ret; }\n"
          << "    }\n"
          << "    switch (selected_branch_[" << dispatch_index << "U]) {\n";
  for (size_t b = 0U; b < dispatch.branches.size(); ++b) {
    methods << "      case " << b << "U: {\n"
            << "        const size_t offset = " << offset_base << "U + worker_lane;\n"
            << "        return RunMainWorkerSteps(worker_lane, kWmtRows + kWmtBranchOffsets[offset],\n"
            << "                                  kWmtRows + kWmtBranchOffsets[offset + 1U]);\n"
            << "      }\n";
    offset_base += dispatch.branches[b].workers.size();
  }
  methods << "      default: return kFailed;\n"
          << "    }\n"
          << "  }\n\n";
  return true;
}

namespace {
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

bool EmitMtIslandSupport(const DynamicProgramModel &program_model, std::ostringstream &methods) {
  for (const auto &worker : program_model.main_multithread_plan.workers) {
    for (const auto &unit : worker.units) {
      if (unit.kind != ExecutionUnitKind::kStructuredIsland) {
        continue;
      }
      if (unit.root_step_index >= program_model.main_regions[program_model.main_root_region_index].steps.size()) {
        return false;
      }
      const auto &step = program_model.main_regions[program_model.main_root_region_index].steps[unit.root_step_index];
      if (step.kind != ProgramStepKind::kIf) {
        return false;
      }
      methods << "  aclError RunMainStructuredIsland" << unit.root_step_index << "() {\n";
      std::unordered_set<uint32_t> active_regions;
      if (!EmitIfRunCalls(program_model, step, 4U, active_regions, methods)) {
        return false;
      }
      methods << "    return kOk;\n"
              << "  }\n\n";
    }
  }
  return true;
}

void AppendMtFusedKernelRows(const DynamicProgramModel &program_model, MtSupportTables &tables, size_t worker_index,
                             const FusedGroupInfo &group, uint32_t unit_id) {
  auto &rows = tables.rows;
  const auto &worker = program_model.main_multithread_plan.workers[worker_index];
  // The fused unit is atomic: every member's cross-lane waits must hold before it starts
  // (merged per lane to the max progress), and it publishes only the last member's
  // original progress so other lanes keep working.
  std::map<size_t, uint32_t> merged_waits;
  for (size_t member = group.unit_begin; member < group.unit_end; ++member) {
    for (const auto &wait : worker.units[member].waits) {
      auto &required = merged_waits[wait.worker_index];
      required = std::max(required, wait.progress);
    }
  }
  for (const auto &wait : merged_waits) {
    rows.push_back(GeneratedMtRow{MtRowOp::kWait, static_cast<uint32_t>(wait.first), wait.second, unit_id});
  }
  rows.push_back(GeneratedMtRow{
      MtRowOp::kRunKernelImpl, group.fused_dispatch_index, worker.units[group.unit_end - 1U].required_launch_progress,
      PublishedProgress(program_model, worker_index, worker.units[group.unit_end - 1U].progress)});
}

int FusedWorkerUnitRole(const DynamicProgramModel &program_model, size_t worker_index, size_t unit_index,
                        const FusedGroupInfo **out_group) {
  for (const auto &group : program_model.main_fused_groups) {
    if (!group.from_multithread || (group.worker_index != worker_index) || (unit_index < group.unit_begin) ||
        (unit_index >= group.unit_end)) {
      continue;
    }
    const bool is_start = (unit_index == group.unit_begin);
    if (is_start && (out_group != nullptr)) {
      *out_group = &group;
    }
    return is_start ? 1 : 0;
  }
  return -1;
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
      const FusedGroupInfo *fused_group = nullptr;
      const int fused_role = FusedWorkerUnitRole(program_model, worker_index, local_index, &fused_group);
      if (fused_role == 0) {
        continue;  // fused member: covered by the fused row emitted at the group start
      }
      if (fused_group != nullptr) {
        AppendMtFusedKernelRows(program_model, tables, worker_index, *fused_group, unit_id);
        continue;
      }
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

bool CollectMtBranchRows(const DynamicProgramModel &program_model, MtSupportTables &tables,
                         std::ostringstream &methods) {
  auto &rows = tables.rows;
  auto &branch_offsets = tables.branch_offsets;
  const auto &dispatches = program_model.main_multithread_plan.branch_dispatches;
  for (size_t d = 0U; d < dispatches.size(); ++d) {
    if (!EmitBranchDispatch(program_model, dispatches[d], d, branch_offsets.size(), methods)) {
      return false;
    }
    for (const auto &branch : dispatches[d].branches) {
      for (size_t lane = 0U; lane < branch.workers.size(); ++lane) {
        branch_offsets.push_back(rows.size());
        for (const auto &unit : branch.workers[lane].units) {
          AppendMtWaits(tables, unit, unit.kernel_index);
          if (!AppendMtKernel(program_model, tables, lane, unit)) {
            return false;
          }
        }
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

  methods << "  static constexpr MtRow kWmtRows[] = {\n";
  constexpr const char *op_names[] = {"kWait", "kRunKernel", "kRunIsland", "kRunKernelImpl", "kRunBranchDispatch"};
  for (const auto &row : rows) {
    methods << "    MtRow{MtOp::" << op_names[static_cast<size_t>(row.op)] << ", " << row.a << "U, " << row.b << "U, "
            << row.c << "U},\n";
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

void EmitMtDispatch(const DynamicProgramModel &program_model, const MtSupportTables &tables, std::ostream &methods) {
  methods << "  aclError RunMainIsland(const uint32_t index) {\n    switch (index) {\n";
  for (const uint32_t root_step_index : tables.island_cases) {
    methods << "      case " << root_step_index << "U: return RunMainStructuredIsland" << root_step_index << "();\n";
  }
  methods << "      default: return kFailed;\n    }\n  }\n\n";
  const auto &dispatches = program_model.main_multithread_plan.branch_dispatches;
  if (!dispatches.empty()) {
    methods << "  aclError RunMainBranch(const uint32_t index, const size_t worker_lane) {\n    switch (index) {\n";
    for (size_t d = 0U; d < dispatches.size(); ++d) {
      methods << "      case " << d << "U: return RunMainBranchDispatch" << d << "(worker_lane);\n";
    }
    methods << "      default: return kFailed;\n    }\n  }\n\n";
  }
}

}  // namespace

std::string EmitMultiThreadProgramConfig(const DynamicProgramModel &program_model) {
  if (!program_model.main_multithread_enabled) {
    return {};
  }
  const auto &plan = program_model.main_multithread_plan;
  std::ostringstream out;
  out << "  static constexpr size_t kMainWorkerCount = " << plan.workers.size() << "U;\n"
      << "  static constexpr uint32_t kMainWorkerTypes[] = {";
  for (size_t i = 0U; i < plan.workers.size(); ++i) {
    if (i > 0U) {
      out << ", ";
    }
    out << static_cast<uint32_t>(plan.workers[i].type) << "U";
  }
  out << "};\n";
  if (!plan.branch_dispatches.empty()) {
    out << "  static constexpr size_t kMainBranchCount = " << plan.branch_dispatches.size() << "U;\n";
  }
  if (plan.RequiresSubmissionWait()) {
    out << "  static constexpr size_t kMainLaunchWorkerIndex = " << plan.launch_worker_index << "U;\n";
  }
  return out.str();
}

std::string EmitMultiThreadProgramSupport(const DynamicProgramModel &program_model) {
  if (!program_model.main_multithread_enabled) {
    return {};
  }
  std::ostringstream methods;
  MtSupportTables tables;
  if (!EmitMtIslandSupport(program_model, methods) || !CollectMtWorkerRows(program_model, tables) ||
      !CollectMtBranchRows(program_model, tables, methods)) {
    return {};
  }
  EmitMtStaticTables(tables, methods);
  EmitMtDispatch(program_model, tables, methods);
  return methods.str();
}

namespace {
std::string SharedBodyKey(const SharedExecBody &body) {
  std::ostringstream key;
  const auto text = [&key](const std::string &value) { key << value.size() << ':' << value; };
  key << body.ops.size() << ':';
  for (const auto &op : body.ops) {
    text(KernelCallKey(op));
    key << static_cast<uint32_t>(op.return_policy) << ':';
    key << op.chains.size() << '[';
    for (const auto id : op.chains) {
      key << id << (body.local_chains.count(id) != 0U ? 'L' : 'G') << ',';
    }
    key << ']';
  }
  return key.str();
}

bool NormalizeSharedBody(const std::vector<const DynamicKernelCodegenInfo *> &kernels, const std::set<uint32_t> &locals,
                         SharedExecBody &body, ExecCall &call, size_t graph_chain_count) {
  if (kernels.empty()) {
    return false;
  }
  std::map<uint32_t, uint32_t> chain_ids;
  for (const auto *kernel : kernels) {
    if (!IsValidKernelDesc(kernel->description)) {
      return false;
    }
    if (kernels.size() > 1U) {
      call.member_names.push_back(kernel->execution_node_name);
    }
    auto op = kernel->description;
    for (auto &id : op.chains) {
      const auto inserted = chain_ids.emplace(id, static_cast<uint32_t>(chain_ids.size()));
      if (inserted.second) {
        if (id < graph_chain_count && locals.count(id) != 0U) {
          body.local_chains.insert(inserted.first->second);
        }
        call.chain_ids.push_back(id);
      }
      id = inserted.first->second;
    }
    body.ops.push_back(std::move(op));
  }
  return true;
}

struct SharedExecPlanBuilder {
  DynamicProgramModel &model;
  std::map<std::string, uint32_t> bodies;
  size_t arg_count = 0U;

  uint32_t Add(const std::vector<const DynamicKernelCodegenInfo *> &kernels, const std::set<uint32_t> &locals,
               const std::string &name, bool trace) {
    if (model.exec_calls.size() >= UINT32_MAX || model.shared_bodies.size() >= UINT32_MAX) {
      model.codegen_valid = false;
      return kInvalidProgramIndex;
    }
    SharedExecBody body;
    ExecCall call{};
    call.node_name = name;
    call.trace = trace;
    if (kernels.size() > 1U) {
      call.member_names.reserve(kernels.size());
    }
    if (!NormalizeSharedBody(kernels, locals, body, call, model.graph_chain_count)) {
      return kInvalidProgramIndex;
    }
    if (call.chain_ids.size() > UINT32_MAX - 2U) {
      model.codegen_valid = false;
      return kInvalidProgramIndex;
    }
    const auto count = 2U + call.chain_ids.size();
    if (arg_count >= UINT32_MAX - count) {
      model.codegen_valid = false;
      return kInvalidProgramIndex;
    }
    call.arg_offset = static_cast<uint32_t>(arg_count);
    arg_count += count;
    const auto key = SharedBodyKey(body);
    const auto inserted = bodies.emplace(key, static_cast<uint32_t>(model.shared_bodies.size()));
    if (inserted.second) {
      body.symbol =
          (kernels.size() > 1U ? "Fused" + std::to_string(kernels.size()) + "_" : "") + kernels.front()->kernel_type;
      model.shared_bodies.push_back(std::move(body));
    }
    call.body = inserted.first->second;
    const auto index = static_cast<uint32_t>(model.exec_calls.size());
    model.exec_calls.push_back(std::move(call));
    return index;
  }
};

void AssignSharedBodyNames(std::vector<SharedExecBody> &bodies) {
  std::map<std::string, size_t> counts;
  std::set<std::string> occupied;
  for (auto &body : bodies) {
    std::string stem;
    bool separator = false;
    for (const char ch : body.symbol) {
      if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
        if (separator && !stem.empty()) {
          stem += '_';
        }
        stem += ch;
        separator = false;
      } else {
        separator = true;
      }
    }
    body.symbol = stem.empty() ? "Kernel" : std::move(stem);
    ++counts[body.symbol];
    occupied.insert(body.symbol);
  }
  std::map<std::string, size_t> next;
  for (auto &body : bodies) {
    const auto stem = body.symbol;
    if (counts[stem] > 1U) {
      auto &suffix = next[stem];
      do {
        body.symbol = stem + "_" + std::to_string(++suffix);
      } while (occupied.count(body.symbol) != 0U);
      occupied.insert(body.symbol);
    }
    body.symbol = "Exec_" + body.symbol;
  }
}

}  // namespace

void BuildSharedExecPlan(DynamicProgramModel &model) {
  SharedExecPlanBuilder builder{model, {}, 0U};
  if (model.chains.size() >= UINT32_MAX || model.main.size() >= kFusedDispatchBase ||
      model.main_fused_groups.size() >= kFusedDispatchBase) {
    model.codegen_valid = false;
    return;
  }
  if (!model.main_multithread_enabled) {
    for (size_t i = 0U; i < model.main.size(); ++i) {
      if (model.main[i].impl_type == KernelImplType::kCodegenImpl &&
          model.main_fused_member_kernels.count(static_cast<uint32_t>(i)) == 0U) {
        model.direct_impl_indices.emplace(static_cast<uint32_t>(i),
                                          static_cast<uint32_t>(model.direct_impl_indices.size()));
      }
    }
    for (const auto &group : model.main_fused_groups) {
      model.direct_impl_indices.emplace(group.fused_dispatch_index,
                                        static_cast<uint32_t>(model.direct_impl_indices.size()));
    }
  }
  for (auto *phase : {&model.init, &model.main, &model.deinit}) {
    for (size_t i = 0U; i < phase->size(); ++i) {
      auto &kernel = (*phase)[i];
      if (kernel.impl_type != KernelImplType::kCodegenImpl ||
          (phase == &model.main && model.main_fused_member_kernels.count(static_cast<uint32_t>(i)) != 0U)) {
        continue;
      }
      kernel.exec_call_index = builder.Add({&kernel}, {}, kernel.execution_node_name, true);
      if (kernel.exec_call_index == kInvalidProgramIndex) {
        model.codegen_valid = false;
      }
    }
  }
  for (auto &group : model.main_fused_groups) {
    std::vector<const DynamicKernelCodegenInfo *> kernels;
    for (const auto i : group.kernel_indexes) {
      kernels.push_back(&model.main[i]);
    }
    group.exec_call_index = builder.Add(kernels, group.localized_chains, group.group_name, false);
    if (group.exec_call_index == kInvalidProgramIndex) {
      model.codegen_valid = false;
    }
  }
  AssignSharedBodyNames(model.shared_bodies);
}

namespace {
void EmitBoundExecTables(const DynamicProgramModel &model, std::ostream &out) {
  std::ostringstream chain_ids;
  std::ostringstream calls;
  size_t chain_count = 0U;
  for (const auto &call : model.exec_calls) {
    const auto &body = model.shared_bodies[call.body];
    const auto escaped_name = EscapeForStringLiteral(call.node_name);
    if (call.member_names.size() > 1U) {
      for (size_t member = 0U; member < call.member_names.size(); ++member) {
        chain_ids << "    // member " << member << ": " << EscapeForStringLiteral(call.member_names[member]) << ".\n";
      }
    }
    for (size_t j = 0U; j < call.chain_ids.size(); ++j) {
      chain_ids << (j % 8U == 0U ? "    " : " ") << call.chain_ids[j] << "U,";
      if ((j + 1U) % 8U == 0U && j + 1U != call.chain_ids.size()) {
        chain_ids << "\n";
      }
    }
    // A final period keeps names inside one physical comment line, even for zero-chain calls.
    chain_ids << (call.chain_ids.empty() ? "    // " : "  // ") << escaped_name << " -> " << body.symbol << ".\n";
    calls << "    {" << chain_count << "U, " << call.chain_ids.size() << "U, \"" << escaped_name << "\", "
          << (call.trace ? "true" : "false") << "},\n";
    chain_count += call.chain_ids.size();
  }
  out << "  static constexpr std::array<uint32_t, " << chain_count << "U> kExecCallChainIds{{\n"
      << chain_ids.str() << "  }};\n"
      << "  static constexpr std::array<ExecCallDef, " << model.exec_calls.size() << "U> kExecCalls{{\n"
      << calls.str() << "  }};\n"
      << "  static constexpr size_t kBoundArgCount = " << 2U * model.exec_calls.size() + chain_count << "U;\n";
}

bool EmitSharedExecBodies(const DynamicProgramModel &model, std::ostream &out) {
  for (const auto &body : model.shared_bodies) {
    out << "  static ge::graphStatus " << body.symbol << "(gert::KernelContext *raw) {\n"
        << "    const auto *binding = reinterpret_cast<const BoundArg *>(raw);\n    (void)binding;\n";
    if (std::any_of(body.ops.begin(), body.ops.end(), KernelNeedsSelf)) {
      out << "    const auto *self = binding[0U].self;\n";
    }
    for (const auto local : body.local_chains) {
      out << "    gert::Chain local_chain_" << local << "{};\n";
    }
    for (const auto &op : body.ops) {
      std::vector<std::string> chains;
      for (const auto id : op.chains) {
        chains.push_back(body.local_chains.count(id) != 0U ? "local_chain_" + std::to_string(id)
                                                           : "(*binding[" + std::to_string(2U + id) + "U].chain)");
      }
      const auto rendered = RenderKernelCall(op, chains);
      if (rendered.empty()) {
        return false;
      }
      out << "    {\n" << rendered << "    }\n";
    }
    if (body.ops.back().return_policy != KernelReturnPolicy::kForward) {
      out << "    return ge::GRAPH_SUCCESS;\n";
    }
    out << "  }\n";
  }
  return true;
}

}  // namespace

std::string EmitBoundExecSupport(const DynamicProgramModel &model) {
  std::ostringstream out;
  EmitBoundExecTables(model, out);
  if (!EmitSharedExecBodies(model, out)) {
    return {};
  }
  if (!model.main_multithread_enabled) {
    out << EmitDirectImpls(model);
  }
  return out.str();
}

}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
