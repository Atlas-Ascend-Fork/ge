/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "cacheable_func_handle_pass.h"

#include <algorithm>
#include <unordered_set>
#include <vector>

#include "common/checker.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/engine/aicore/resolve_func_handle_kernel_code_builder.h"

namespace gert {
namespace om2 {
namespace {
struct ResolveKernelStats {
  std::vector<size_t> ref_count;
  std::unordered_set<uint32_t> main_output_chains;
  std::unordered_set<uint32_t> constant_chains;
};

ge::Status CollectResolveKernelStats(const ProgramInfo &program_info, ResolveKernelStats &stats) {
  const auto &main = program_info.main;
  stats.ref_count.resize(main.kernels.size(), 0U);
  for (const auto &region : main.regions) {
    for (const auto &step : region.steps) {
      if (step.kind == ProgramStepKind::kKernel) {
        GE_ASSERT_TRUE(step.kernel_index < main.kernels.size());
        ++stats.ref_count[step.kernel_index];
      }
    }
  }
  for (const auto &kernel : main.kernels) {
    for (const auto &port : kernel.outputs) {
      stats.main_output_chains.insert(port.chain_index);
    }
  }
  for (const auto &chain : program_info.chains) {
    if (chain.source_kind == ChainSourceKind::kConstant) {
      stats.constant_chains.insert(chain.index);
    }
  }
  return ge::SUCCESS;
}

size_t RewriteCacheableResolvers(ProgramInfo &program_info, const ResolveKernelStats &stats) {
  auto &main = program_info.main;
  const auto valid_port = [](const KernelPortInfo &port) { return port.chain_index != kInvalidProgramIndex; };
  size_t count = 0U;
  for (size_t i = 0U; i < main.kernels.size(); ++i) {
    auto &kernel = main.kernels[i];
    if (kernel.is_custom_kernel || (kernel.kernel_type != "ResolveKernelFuncHandle") ||
        (kernel.impl_type != KernelImplType::kRunFuncImpl) ||
        ((kernel.output_policy != OutputCreatePolicy::kGraphBound) &&
         (kernel.output_policy != OutputCreatePolicy::kOutputsCreator)) ||
        (kernel.inputs.size() != 4U) || (kernel.outputs.size() != 1U) || (stats.ref_count[i] != 1U) ||
        !std::all_of(kernel.inputs.begin(), kernel.inputs.end(), valid_port) || !valid_port(kernel.outputs[0U])) {
      continue;
    }
    const auto name_chain = kernel.inputs[2U].chain_index;
    const bool name_is_const =
        (stats.main_output_chains.count(name_chain) == 0U) && (stats.constant_chains.count(name_chain) != 0U);
    kernel.code_builder = CreateCacheableResolveFuncHandleCodeBuilder(
        program_info.func_handle_cache_slot_count++, kernel.inputs[0U].chain_index, kernel.inputs[1U].chain_index,
        name_chain, kernel.inputs[3U].chain_index, kernel.outputs[0U].chain_index, name_is_const);
    kernel.impl_type = KernelImplType::kCodegenImpl;
    // This fixed RT2 kernel has only the registry's default NullCreator.
    kernel.output_policy = OutputCreatePolicy::kGraphBound;
    ++count;
  }
  return count;
}
}  // namespace

ge::Status CacheableFuncHandlePass::Run(ProgramInfo &program_info, const ProgramOptimizeOption &option, bool &changed) {
  (void)option;
  changed = false;

  // 1. Count kernel references and identify constant inputs.
  ResolveKernelStats stats;
  const auto status = CollectResolveKernelStats(program_info, stats);
  if (status != ge::SUCCESS) {
    return status;
  }

  // 2. Rewrite eligible ResolveKernelFuncHandle kernels.
  const auto count = RewriteCacheableResolvers(program_info, stats);
  changed = count != 0U;
  GELOGI("[OM2][Pass][CacheableFuncHandle] Enabled cached ResolveKernelFuncHandle count=%zu", count);
  return ge::SUCCESS;
}
}  // namespace om2
}  // namespace gert
