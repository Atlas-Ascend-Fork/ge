/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "memory_fast_path_pass.h"

#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "securec.h"
#include "common/checker.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/memory/memory_kernel_code_builder.h"
#include "exe_graph/runtime/continuous_vector.h"

namespace gert {
namespace om2 {
namespace {
bool IsConstantEmptySizes(const ProgramInfo &program, uint32_t sizes,
                          const std::unordered_map<uint32_t, size_t> &output_counts,
                          const std::unordered_map<uint32_t, ChainSourceKind> &sources) {
  const auto source = sources.find(sizes);
  if ((output_counts.count(sizes) != 0U) || (source == sources.end()) ||
      (source->second != ChainSourceKind::kConstant)) {
    return false;
  }
  for (const auto &entry : program.exec_const_entries) {
    if ((entry.chain_index != sizes) || entry.is_string || entry.is_inline ||
        (entry.size < sizeof(gert::ContinuousVector)) || (entry.blob_offset > program.exec_const_blob.size()) ||
        (entry.size > program.exec_const_blob.size() - entry.blob_offset)) {
      continue;
    }
    size_t fields[2U] = {};
    if (memcpy_s(fields, sizeof(fields), program.exec_const_blob.data() + entry.blob_offset, sizeof(fields)) != EOK) {
      return false;
    }
    return fields[1U] == 0U;
  }
  return false;
}
struct MemoryChainStats {
  std::vector<size_t> ref_count;
  std::unordered_map<uint32_t, size_t> main_output_counts;
  std::unordered_map<uint32_t, ChainSourceKind> sources;
};

struct MemoryRewriteCounts {
  size_t pruned_alloc = 0U;
  size_t pruned_free = 0U;
  size_t alloc_batch = 0U;
  size_t free_batch = 0U;
  size_t free_mem = 0U;
  size_t free_tensor = 0U;
};

ge::Status CollectMemoryChainStats(const ProgramInfo &program_info, MemoryChainStats &stats) {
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
      ++stats.main_output_counts[port.chain_index];
    }
  }
  for (const auto &chain : program_info.chains) {
    stats.sources.emplace(chain.index, chain.source_kind);
  }
  return ge::SUCCESS;
}

bool IsValidPort(const KernelPortInfo &port, const MemoryChainStats &stats) {
  return (port.chain_index != kInvalidProgramIndex) && (stats.sources.count(port.chain_index) != 0U);
}

bool HasSupportedOutputPolicy(const KernelProgramInfo &kernel) {
  return (kernel.output_policy == OutputCreatePolicy::kGraphBound) ||
         (kernel.output_policy == OutputCreatePolicy::kOutputsCreator);
}

void RewriteAllocBatchKernels(ProgramInfo &program_info, MemoryChainStats &stats,
                              std::unordered_set<uint32_t> &pruned_empty_batch_chains, MemoryRewriteCounts &counts) {
  auto &main = program_info.main;
  for (size_t i = 0U; i < main.kernels.size(); ++i) {
    auto &kernel = main.kernels[i];
    if (kernel.is_custom_kernel || (kernel.kernel_type != "AllocBatchHbm") || (stats.ref_count[i] != 1U) ||
        (kernel.impl_type != KernelImplType::kRunFuncImpl) || !HasSupportedOutputPolicy(kernel) ||
        (kernel.inputs.size() != 2U) || (kernel.outputs.size() != 1U) || !IsValidPort(kernel.inputs[0U], stats) ||
        !IsValidPort(kernel.inputs[1U], stats) || !IsValidPort(kernel.outputs[0U], stats)) {
      continue;
    }
    const auto alloc = kernel.inputs[0U].chain_index;
    const auto sizes = kernel.inputs[1U].chain_index;
    const auto addrs = kernel.outputs[0U].chain_index;
    // Replacing the creator requires exclusive ownership even for the dynamic path.
    if ((stats.main_output_counts[addrs] != 1U) || (stats.sources.at(addrs) != ChainSourceKind::kKernelOutput)) {
      continue;
    }
    kernel.output_policy = OutputCreatePolicy::kCodegenImpl;
    if (IsConstantEmptySizes(program_info, sizes, stats.main_output_counts, stats.sources)) {
      kernel.impl_type = KernelImplType::kEmptyImpl;
      kernel.code_builder = CreateEmptyBatchHbmOutputCodeBuilder(addrs);
      pruned_empty_batch_chains.insert(addrs);
      ++counts.pruned_alloc;
    } else {
      kernel.impl_type = KernelImplType::kCodegenImpl;
      kernel.code_builder = CreateAllocBatchHbmCodeBuilder(alloc, sizes, addrs);
      ++counts.alloc_batch;
    }
  }
}

void RewriteFreeKernels(ProgramBlock &main, const MemoryChainStats &stats,
                        const std::unordered_set<uint32_t> &pruned_empty_batch_chains, MemoryRewriteCounts &counts) {
  for (size_t i = 0U; i < main.kernels.size(); ++i) {
    auto &kernel = main.kernels[i];
    if (kernel.is_custom_kernel || (stats.ref_count[i] != 1U) || (kernel.impl_type != KernelImplType::kRunFuncImpl) ||
        (kernel.inputs.size() != 1U) || !kernel.outputs.empty() || !IsValidPort(kernel.inputs[0U], stats)) {
      continue;
    }
    const auto addrs = kernel.inputs[0U].chain_index;
    if ((kernel.kernel_type == "FreeBatchHbm") && (pruned_empty_batch_chains.count(addrs) != 0U)) {
      kernel.impl_type = KernelImplType::kEmptyImpl;
      kernel.code_builder.reset();
      ++counts.pruned_free;
      continue;
    }
    if (!HasSupportedOutputPolicy(kernel)) {
      continue;
    }
    if (kernel.kernel_type == "FreeBatchHbm") {
      kernel.code_builder = CreateFreeBatchHbmCodeBuilder(addrs);
      ++counts.free_batch;
    } else if (kernel.kernel_type == "FreeMemory") {
      kernel.code_builder = CreateFreeMemoryCodeBuilder(addrs);
      ++counts.free_mem;
    } else if (kernel.kernel_type == "FreeTensorMemory") {
      kernel.code_builder = CreateFreeTensorMemoryCodeBuilder(addrs);
      ++counts.free_tensor;
    } else {
      continue;
    }
    kernel.impl_type = KernelImplType::kCodegenImpl;
    kernel.output_policy = OutputCreatePolicy::kGraphBound;
  }
}
}  // namespace

ge::Status MemoryFastPathPass::Run(ProgramInfo &program_info, const ProgramOptimizeOption &option, bool &changed) {
  changed = false;
  if (option.thread_num > 1U) {
    return ge::SUCCESS;
  }
  // 1. Collect kernel reference counts and chain sources and writers.
  MemoryChainStats stats;
  const auto status = CollectMemoryChainStats(program_info, stats);
  if (status != ge::SUCCESS) {
    return status;
  }

  // 2. Rewrite batch allocators, including constant empty batches.
  std::unordered_set<uint32_t> pruned_empty_batch_chains;
  MemoryRewriteCounts counts;
  RewriteAllocBatchKernels(program_info, stats, pruned_empty_batch_chains, counts);

  // 3. Rewrite frees and prune frees for empty batches.
  RewriteFreeKernels(program_info.main, stats, pruned_empty_batch_chains, counts);
  changed = (counts.pruned_alloc + counts.pruned_free + counts.alloc_batch + counts.free_batch + counts.free_mem +
             counts.free_tensor) != 0U;
  GELOGI(
      "[OM2][Pass][MemoryFastPath] pruned_empty_batch_alloc=%zu pruned_empty_batch_free=%zu alloc_batch=%zu "
      "free_batch=%zu free_mem=%zu free_tensor=%zu",
      counts.pruned_alloc, counts.pruned_free, counts.alloc_batch, counts.free_batch, counts.free_mem,
      counts.free_tensor);
  return ge::SUCCESS;
}
}  // namespace om2
}  // namespace gert
