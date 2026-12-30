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
#include <array>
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
                    DirectMainRuns *direct_runs = nullptr, uint32_t region = kInvalidProgramIndex,
                    uint32_t step_index = kInvalidProgramIndex) {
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
    calls << current_indent << "  case " << branch.selector_value << "U:\n"
          << current_indent << "    if constexpr (Trace) { TraceBranch(" << region << "U, " << step_index << "U, "
          << step.if_info.selector_chain_index << "U, " << branch.selector_value << "U, " << branch.region_index
          << "U); }\n";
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
    if (!ops_first) {
      calls << ", ";
    }
    ops_first = false;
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
    calls << current_indent << "OM2_ASSERT_SUCCESS(RunMainDirectSteps<Trace>(main_run_slices_[" << run_id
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
    if (!seq_first) {
      calls << ", ";
    }
    seq_first = false;
    calls << steps[index].kernel_index << "U";
  }
  calls << "};\n"
        << current_indent << "OM2_ASSERT_SUCCESS(RunKernelSequence<Trace>(kMainKernelPhase, " << ops_name << ", "
        << seq_name << ", ArraySize(" << seq_name << ")));\n";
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
    if (!EmitIfRunCalls(program_model, step, indent, active_regions, calls, direct_runs, region_index,
                        static_cast<uint32_t>(step_index))) {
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
  output = "    OM2_ASSERT_SUCCESS(RunMainDirectSteps<Trace>(0U, main_direct_steps_.size()));\n";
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

std::string EmitDirectImpls(const DynamicProgramModel &model, bool debug = false) {
  std::ostringstream entries;
  const auto append = [&](uint32_t dispatch, uint32_t call) {
    const auto &binding = model.exec_calls[call];
    entries << "    {" << dispatch << "U, " << call << "U, &" << model.shared_bodies[binding.body].symbol
            << (debug ? "<true>" : "<false>") << "},  // " << EscapeForStringLiteral(binding.node_name) << ".\n";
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
  return "  static constexpr std::array<DirectImplDef, " + std::to_string(model.direct_impl_indices.size()) + "U> " +
         (debug ? "kDebugMainDirectImpls" : "kMainDirectImpls") + "{{\n" + entries.str() + "  }};\n";
}

namespace {
void CollectFusedGroupMembers(const DynamicProgramModel &model, FusedGroupInfo &group) {
  const auto &region = model.main_regions[group.region_index];
  for (size_t step = group.step_begin; step < group.step_end; ++step) {
    const auto index = region.steps[step].kernel_index;
    if (model.main[index].impl_type != KernelImplType::kEmptyImpl) {
      group.kernel_indexes.push_back(index);
    }
  }
  group.group_name = "main_fused_r" + std::to_string(group.region_index) + "_s" + std::to_string(group.step_begin);
}
}  // namespace

std::vector<FusedGroupInfo> AnalyzeFusableGroups(const DynamicProgramModel &model,
                                                 const std::vector<SerialFusedGroupPlan> &plans) {
  std::vector<FusedGroupInfo> groups;
  if (model.main_regions.empty()) {
    return groups;
  }
  for (const auto &plan : plans) {
    FusedGroupInfo group;
    group.region_index = plan.region_index;
    group.step_begin = plan.step_begin;
    group.step_end = plan.step_end;
    group.localized_chains.insert(plan.localized_chains.begin(), plan.localized_chains.end());
    groups.push_back(std::move(group));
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
    for (const auto &step : model.main_regions[region].steps) {
      if (step.kind == ProgramStepKind::kKernel && step.kernel_index < total.size()) {
        ++total[step.kernel_index];
      }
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
               const std::string &name, uint32_t phase, uint32_t kernel_index, std::vector<uint32_t> members = {}) {
    if (model.exec_calls.size() >= UINT32_MAX || model.shared_bodies.size() >= UINT32_MAX) {
      model.codegen_valid = false;
      return kInvalidProgramIndex;
    }
    SharedExecBody body;
    ExecCall call{};
    call.node_name = name;
    call.phase = phase;
    call.kernel_index = kernel_index;
    call.member_indices = std::move(members);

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
  uint32_t phase_index = 0U;
  for (auto *phase : {&model.init, &model.main, &model.deinit}) {
    for (size_t i = 0U; i < phase->size(); ++i) {
      auto &kernel = (*phase)[i];
      if (kernel.impl_type != KernelImplType::kCodegenImpl ||
          (phase == &model.main && model.main_fused_member_kernels.count(static_cast<uint32_t>(i)) != 0U)) {
        continue;
      }
      kernel.exec_call_index =
          builder.Add({&kernel}, {}, kernel.execution_node_name, phase_index, static_cast<uint32_t>(i));
      if (kernel.exec_call_index == kInvalidProgramIndex) {
        model.codegen_valid = false;
      }
    }
    ++phase_index;
  }
  for (auto &group : model.main_fused_groups) {
    std::vector<const DynamicKernelCodegenInfo *> kernels;
    for (const auto i : group.kernel_indexes) {
      kernels.push_back(&model.main[i]);
    }
    group.exec_call_index = builder.Add(kernels, group.localized_chains, group.group_name, 1U,
                                        group.fused_dispatch_index, group.kernel_indexes);
    if (group.exec_call_index == kInvalidProgramIndex) {
      model.codegen_valid = false;
    }
  }
  AssignSharedBodyNames(model.shared_bodies);
}

namespace {
std::string EmitExecArray(const char *type, const std::string &values, size_t count, const std::string &name,
                          SharedPlanData &shared, std::ostream &out) {
  const auto reference = shared.Declare(type, values, count, true);
  out << "  inline static constexpr const auto &" << name << " = " << reference << ";\n";
  return reference;
}

void EmitBoundExecTables(const DynamicProgramModel &model, std::ostream &out, const std::string &prefix,
                         SharedPlanData &shared) {
  std::ostringstream chain_ids;
  std::ostringstream calls;
  size_t chain_count = 0U;
  size_t member_count = 0U;
  std::ostringstream members;
  for (const auto &call : model.exec_calls) {
    for (const auto member : call.member_indices) {
      members << " " << member << "U,";
    }
    member_count += call.member_indices.size();
  }
  const auto member_reference =
      EmitExecArray("uint32_t", members.str(), member_count, "k" + prefix + "ExecMembers", shared, out);
  size_t member_offset = 0U;
  for (const auto &call : model.exec_calls) {
    const auto &body = model.shared_bodies[call.body];
    const auto escaped_name = EscapeForStringLiteral(call.node_name);

    for (size_t j = 0U; j < call.chain_ids.size(); ++j) {
      chain_ids << (j % 8U == 0U ? "    " : " ") << call.chain_ids[j] << "U,";
      if ((j + 1U) % 8U == 0U && j + 1U != call.chain_ids.size()) {
        chain_ids << "\n";
      }
    }
    // A final period keeps names inside one physical comment line, even for zero-chain calls.
    chain_ids << (call.chain_ids.empty() ? "    // " : "  // ") << escaped_name << " -> " << body.symbol << ".\n";
    calls << "    {" << chain_count << "U, " << call.chain_ids.size() << "U, \"" << escaped_name << "\", " << call.phase
          << "U, " << call.kernel_index << "U, "
          << (call.member_indices.empty() ? "{nullptr, 0U}"
                                          : "{" + member_reference + ".data() + " + std::to_string(member_offset) +
                                                "U, " + std::to_string(call.member_indices.size()) + "U}")
          << "},\n";
    member_offset += call.member_indices.size();
    chain_count += call.chain_ids.size();
  }
  EmitExecArray("uint32_t", "\n" + chain_ids.str() + "  ", chain_count, "k" + prefix + "ExecCallChainIds", shared, out);
  EmitExecArray("ExecCallDef", "\n" + calls.str() + "  ", model.exec_calls.size(), "k" + prefix + "ExecCalls", shared,
                out);
  out << "  static constexpr size_t k" << prefix << "BoundArgCount = " << 2U * model.exec_calls.size() + chain_count
      << "U;\n";
}

bool EmitSharedExecBodies(const DynamicProgramModel &model, std::ostream &out) {
  for (const auto &body : model.shared_bodies) {
    out << "  template <bool Trace = false>\n  static ge::graphStatus " << body.symbol
        << "(gert::KernelContext *raw) {\n"
        << "    const auto *binding = reinterpret_cast<const BoundArg *>(raw);\n    (void)binding;\n";
    if (std::any_of(body.ops.begin(), body.ops.end(), KernelNeedsSelf)) {
      out << "    const auto *self = binding[0U].self;\n";
    }
    for (const auto local : body.local_chains) {
      out << "    gert::Chain local_chain_" << local << "{};\n";
    }
    for (size_t member = 0U; member < body.ops.size(); ++member) {
      const auto &op = body.ops[member];
      std::vector<std::string> chains;
      for (const auto id : op.chains) {
        chains.push_back(body.local_chains.count(id) != 0U ? "local_chain_" + std::to_string(id)
                                                           : "(*binding[" + std::to_string(2U + id) + "U].chain)");
      }
      const auto rendered = RenderKernelCall(op, chains);
      if (rendered.empty()) {
        return false;
      }
      out << "    if constexpr (Trace) {\n"
          << "      TraceBoundMember(binding, " << member << "U, true);\n"
          << "      const auto status = [&]() -> ge::graphStatus {\n"
          << rendered;
      if (op.return_policy != KernelReturnPolicy::kForward) {
        out << "        return ge::GRAPH_SUCCESS;\n";
      }
      out << "      }();\n"
          << "      if (status != ge::GRAPH_SUCCESS) { return status; }\n"
          << "      TraceBoundMember(binding, " << member << "U, false);\n";
      if (op.return_policy == KernelReturnPolicy::kForward) {
        out << "      return status;\n";
      }
      out << "    } else {\n" << rendered << "    }\n";
    }
    if (body.ops.back().return_policy != KernelReturnPolicy::kForward) {
      out << "    return ge::GRAPH_SUCCESS;\n";
    }
    out << "  }\n";
  }
  return true;
}

}  // namespace

void MergeSharedExecBodies(DynamicProgramModel &serial, DynamicProgramModel &mt) {
  std::vector<SharedExecBody> shared;
  std::map<std::string, uint32_t> ids;
  for (auto *model : {&serial, &mt}) {
    std::vector<uint32_t> mapping;
    for (const auto &body : model->shared_bodies) {
      const auto inserted = ids.emplace(SharedBodyKey(body), static_cast<uint32_t>(shared.size()));
      if (inserted.second) {
        shared.push_back(body);
        // BuildSharedExecPlan already assigned names; assign the combined dictionary once more.
        shared.back().symbol.erase(0U, 5U);
      }
      mapping.push_back(inserted.first->second);
    }
    for (auto &call : model->exec_calls) {
      call.body = mapping[call.body];
    }
  }
  AssignSharedBodyNames(shared);
  serial.shared_bodies = shared;
  mt.shared_bodies = std::move(shared);
}

namespace {
struct SparseImplPlan {
  std::array<std::vector<std::array<uint32_t, 3U>>, 3U> phases;
  std::vector<uint32_t> bodies;
};

bool BuildSparseImplPlan(const DynamicProgramModel &model, bool serial, SparseImplPlan &plan) {
  std::map<uint32_t, uint32_t> dictionary;
  size_t phase = 0U;
  for (const auto *kernels : {&model.init, &model.main, &model.deinit}) {
    auto &records = plan.phases[phase++];
    if (serial && kernels == &model.main) {
      continue;
    }
    if (kernels->size() > UINT32_MAX) {
      return false;
    }
    for (uint32_t index = 0U; index < kernels->size(); ++index) {
      const auto &kernel = (*kernels)[index];
      if (kernel.impl_type != KernelImplType::kCodegenImpl || kernel.exec_call_index == kInvalidProgramIndex) {
        continue;
      }
      if (kernel.exec_call_index >= model.exec_calls.size()) {
        return false;
      }
      const auto &call = model.exec_calls[kernel.exec_call_index];
      if (call.body >= model.shared_bodies.size() || plan.bodies.size() >= UINT32_MAX) {
        return false;
      }
      const auto inserted = dictionary.emplace(call.body, static_cast<uint32_t>(plan.bodies.size()));
      if (inserted.second) {
        plan.bodies.push_back(call.body);
      }
      records.push_back({index, kernel.exec_call_index, inserted.first->second});
    }
  }
  return true;
}

void EmitSparseImplTables(const SparseImplPlan &plan, const std::string &prefix, std::ostringstream &out,
                          SharedPlanData &shared) {
  const char *phases[] = {"Init", "Main", "Deinit"};
  for (size_t phase = 0U; phase < 3U; ++phase) {
    if (prefix.empty() && phase == 1U) {
      continue;
    }
    const auto &records = plan.phases[phase];
    std::ostringstream values;
    for (const auto &record : records) {
      values << "    {" << record[0] << "U, " << record[1] << "U, " << record[2] << "U},\n";
    }
    EmitExecArray("SparseImplDef", "\n" + values.str() + "  ", records.size(), "k" + prefix + phases[phase] + "Impls",
                  shared, out);
  }
}

void EmitImplFunctionDictionary(const DynamicProgramModel &model, const SparseImplPlan &plan, const std::string &prefix,
                                std::ostringstream &out) {
  for (const bool debug : {false, true}) {
    out << "  static constexpr std::array<RunKernelFunc, " << plan.bodies.size() << "U> k" << prefix
        << (debug ? "Debug" : "") << "ImplFunctions{{\n";
    for (const auto body : plan.bodies) {
      out << "    &" << model.shared_bodies[body].symbol << (debug ? "<true>" : "<false>") << ",\n";
    }
    out << "  }};\n";
  }
}

void EmitSparseBindingsRoot(const DynamicProgramModel &model, const std::string &prefix, std::ostringstream &out) {
  const auto ref = [](const std::string &name) { return "{" + name + ".data(), " + name + ".size()}"; };
  const char *phases[] = {"Init", "Main", "Deinit"};
  out << "  inline static const ExecBindings k" << prefix << "Bindings = {\n    "
      << ref("k" + prefix + "ExecCallChainIds") << ", " << ref("k" + prefix + "ExecCalls") << ", k" << prefix
      << "BoundArgCount,\n    {";
  for (const auto *name : phases) {
    out << (prefix.empty() && std::string(name) == "Main" ? "{nullptr, 0U}" : ref("k" + prefix + name + "Impls"))
        << ",";
  }
  out << "}, " << (prefix.empty() ? ref("kMainDirectImpls") : "{nullptr, 0U}") << ", " << model.graph_chain_count
      << "U, ";
  out << (prefix.empty() ? ref("kDebugMainDirectImpls") : "{nullptr, 0U}") << ",\n    "
      << ref("k" + prefix + "ImplFunctions") << ", " << ref("k" + prefix + "DebugImplFunctions") << "\n  };\n";
}
}  // namespace

std::string EmitViewExecBindings(const DynamicProgramModel &model, const std::string &prefix, bool emit_bodies,
                                 SharedPlanData &shared) {
  std::ostringstream out;
  EmitBoundExecTables(model, out, prefix, shared);
  if (emit_bodies && !EmitSharedExecBodies(model, out)) {
    return {};
  }
  SparseImplPlan plan;
  if (!BuildSparseImplPlan(model, prefix.empty(), plan)) {
    return {};
  }
  EmitSparseImplTables(plan, prefix, out, shared);
  EmitImplFunctionDictionary(model, plan, prefix, out);
  if (prefix.empty()) {
    out << EmitDirectImpls(model) << EmitDirectImpls(model, true);
  }
  EmitSparseBindingsRoot(model, prefix, out);
  return out.str();
}

bool EmitUnboundMtEntries(const DynamicProgramModel &model, std::string &output) {
  if (model.main_root_region_index >= model.main_regions.size() || !model.main_fused_groups.empty()) {
    return false;
  }
  std::ostringstream out;
  const auto &steps = model.main_regions[model.main_root_region_index].steps;
  for (size_t i = 0U; i < steps.size(); ++i) {
    const auto &step = steps[i];
    if (step.kind != ProgramStepKind::kIf) {
      continue;
    }
    std::unordered_set<uint32_t> active;
    out << "  template <bool Trace = false>\n  aclError RunMtConditionS" << i << "() {\n";
    const auto region = step.condition_region_index != kInvalidProgramIndex ? step.condition_region_index
                                                                            : step.if_info.condition_region_index;
    if (region != kInvalidProgramIndex && !EmitRegionRunCalls(model, region, 4U, active, out)) {
      return false;
    }
    out << "    return kOk;\n  }\n  template <bool Trace = false>\n  aclError RunMtIslandS" << i << "() {\n";
    if (!EmitIfRunCalls(model, step, 4U, active, out, nullptr, model.main_root_region_index,
                        static_cast<uint32_t>(i))) {
      return false;
    }
    out << "    return kOk;\n  }\n";
  }
  for (const auto *kind : {"Condition", "Island"}) {
    out << "  template <bool Trace = false>\n  aclError RunMt" << kind
        << "(uint32_t root_step) {\n    switch (root_step) {\n";
    for (size_t i = 0U; i < steps.size(); ++i) {
      if (steps[i].kind == ProgramStepKind::kIf) {
        out << "      case " << i << "U: return RunMt" << kind << "S" << i << "<Trace>();\n";
      }
    }
    out << "      default: return kFailed;\n    }\n  }\n";
  }
  out << "  aclError ReadMtSelector(uint32_t root_step, uint32_t &value) const {\n    switch (root_step) {\n";
  for (size_t i = 0U; i < steps.size(); ++i) {
    if (steps[i].kind == ProgramStepKind::kIf) {
      out << "      case " << i << "U: value = chains_[" << steps[i].if_info.selector_chain_index
          << "U].GetValue<uint32_t>(); return kOk;\n";
    }
  }
  out << "      default: return kFailed;\n    }\n  }\n";
  output = out.str();
  return true;
}

}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert
