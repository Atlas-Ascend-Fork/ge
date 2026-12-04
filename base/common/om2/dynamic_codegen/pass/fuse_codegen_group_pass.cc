/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "fuse_codegen_group_pass.h"

#include <set>
#include <unordered_map>
#include <utility>

#include "framework/common/debug/ge_log.h"

namespace gert {
namespace om2 {
namespace {
struct ChainLocalizationStats {
  std::unordered_map<uint32_t, size_t> producer_uses;
  std::unordered_map<uint32_t, size_t> consumer_uses;
  std::set<uint32_t> excluded_chains;
};

ChainLocalizationStats CollectChainLocalizationStats(const ProgramInfo &program_info) {
  ChainLocalizationStats stats;
  for (const auto &chain : program_info.chains) {
    if (chain.source_kind != ChainSourceKind::kKernelOutput) {
      stats.excluded_chains.insert(chain.index);
    }
  }
  for (const auto *block : {&program_info.init, &program_info.main, &program_info.deinit}) {
    for (const auto &kernel : block->kernels) {
      // Load-created outputs remain in chains_ even when Main prunes their producer.
      if (kernel.output_policy == OutputCreatePolicy::kCodegenImpl) {
        for (const auto &port : kernel.outputs) {
          stats.excluded_chains.insert(port.chain_index);
        }
      }
      if (kernel.impl_type == KernelImplType::kEmptyImpl) {
        continue;
      }
      for (const auto &port : kernel.inputs) {
        ++stats.consumer_uses[port.chain_index];
      }
      for (const auto &port : kernel.outputs) {
        ++stats.producer_uses[port.chain_index];
      }
    }
  }
  for (const auto &region : program_info.main.regions) {
    for (const auto &step : region.steps) {
      if (step.kind == ProgramStepKind::kIf) {
        stats.excluded_chains.insert(step.if_info.selector_chain_index);
      }
    }
  }
  return stats;
}

bool IsLocalizable(uint32_t chain, const ChainLocalizationStats &stats) {
  return (chain != kInvalidProgramIndex) && (stats.excluded_chains.count(chain) == 0U) &&
         (stats.producer_uses.count(chain) != 0U) && (stats.producer_uses.at(chain) == 1U) &&
         (stats.consumer_uses.count(chain) != 0U) && (stats.consumer_uses.at(chain) == 1U);
}

void PlanRegionFusedGroups(const ProgramBlock &main, uint32_t region_index, std::vector<SerialFusedGroupPlan> &groups) {
  constexpr size_t kMaxFusedGroupMembers = 16U;
  const auto &region = main.regions[region_index];
  const auto is_kernel_step = [&region, &main](const size_t step) {
    return (region.steps[step].kind == ProgramStepKind::kKernel) &&
           (region.steps[step].kernel_index < main.kernels.size());
  };
  size_t step = 0U;
  while (step < region.steps.size()) {
    if (!is_kernel_step(step) ||
        (main.kernels[region.steps[step].kernel_index].impl_type != KernelImplType::kCodegenImpl)) {
      ++step;
      continue;
    }
    const size_t group_begin = step;
    size_t last_codegen_step = step;
    size_t member_count = 0U;
    while ((step < region.steps.size()) && is_kernel_step(step)) {
      const auto impl = main.kernels[region.steps[step].kernel_index].impl_type;
      if (impl == KernelImplType::kRunFuncImpl) {
        break;
      }
      if (impl == KernelImplType::kCodegenImpl) {
        ++member_count;
        last_codegen_step = step;
      }
      ++step;
      if (member_count == kMaxFusedGroupMembers) {
        break;
      }
    }
    if (member_count < 2U) {
      continue;
    }
    SerialFusedGroupPlan group;
    group.region_index = region_index;
    group.step_begin = group_begin;
    group.step_end = last_codegen_step + 1U;
    groups.push_back(std::move(group));
  }
}

void CollectGroupLocalizedChains(const ProgramBlock &main, const ChainLocalizationStats &stats,
                                 SerialFusedGroupPlan &group) {
  const auto &region = main.regions[group.region_index];
  std::set<uint32_t> group_inputs;
  for (size_t i = group.step_begin; i < group.step_end; ++i) {
    const auto &kernel = main.kernels[region.steps[i].kernel_index];
    if (kernel.impl_type == KernelImplType::kCodegenImpl) {
      for (const auto &input : kernel.inputs) {
        group_inputs.insert(input.chain_index);
      }
    }
  }
  std::set<uint32_t> localized;
  for (size_t i = group.step_begin; i < group.step_end; ++i) {
    const auto &kernel = main.kernels[region.steps[i].kernel_index];
    if (kernel.impl_type == KernelImplType::kCodegenImpl) {
      for (const auto &output : kernel.outputs) {
        if ((group_inputs.count(output.chain_index) != 0U) && IsLocalizable(output.chain_index, stats)) {
          localized.insert(output.chain_index);
        }
      }
    }
  }
  group.localized_chains.assign(localized.begin(), localized.end());
}

void PlanSerialFusedGroups(const ProgramInfo &program_info, std::vector<SerialFusedGroupPlan> &groups) {
  groups.clear();
  // 1. Count chain uses and identify chains that must stay in the program.
  const auto stats = CollectChainLocalizationStats(program_info);

  // 2. Form contiguous groups of eligible codegen steps within each region.
  for (uint32_t region_index = 0U; region_index < program_info.main.regions.size(); ++region_index) {
    PlanRegionFusedGroups(program_info.main, region_index, groups);
  }

  // 3. Identify chains that can be localized inside each group.
  for (auto &group : groups) {
    CollectGroupLocalizedChains(program_info.main, stats, group);
  }
}
}  // namespace

ge::Status FuseCodegenGroupPass::Run(ProgramInfo &program_info, const ProgramOptimizeOption &option, bool &changed) {
  changed = false;
  if (option.thread_num > 1U) {
    return ge::SUCCESS;
  }
  std::vector<SerialFusedGroupPlan> groups;
  PlanSerialFusedGroups(program_info, groups);
  changed = !program_info.has_serial_fused_groups || (groups != program_info.serial_fused_groups);
  program_info.serial_fused_groups = std::move(groups);
  program_info.has_serial_fused_groups = true;
  size_t fused_members = 0U;
  for (const auto &group : program_info.serial_fused_groups) {
    const auto &region = program_info.main.regions[group.region_index];
    for (size_t step = group.step_begin; step < group.step_end; ++step) {
      fused_members +=
          (program_info.main.kernels[region.steps[step].kernel_index].impl_type == KernelImplType::kCodegenImpl) ? 1U
                                                                                                                 : 0U;
    }
  }
  GELOGI("[OM2][Pass][FuseCodegenGroup] Planned serial fused groups=%zu fused_members=%zu",
         program_info.serial_fused_groups.size(), fused_members);
  return ge::SUCCESS;
}
}  // namespace om2
}  // namespace gert
