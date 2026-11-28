/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "sync_stream_elide_pass.h"

#include <unordered_set>
#include <vector>

#include "common/checker.h"
#include "core/builder/node_types.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/kernel_tags.h"
#include "register/kernel_registry.h"

namespace gert {
namespace om2 {
namespace {
ge::Status CountMainKernelRefs(const ProgramBlock &main, std::vector<size_t> &ref_count) {
  for (const auto &region : main.regions) {
    for (const auto &step : region.steps) {
      if (step.kind == ProgramStepKind::kKernel) {
        GE_ASSERT_TRUE(step.kernel_index < main.kernels.size());
        ++ref_count[step.kernel_index];
      }
    }
  }
  return ge::SUCCESS;
}

bool TouchesStream(const std::vector<KernelPortInfo> &ports, const std::unordered_set<uint32_t> &stream_chains) {
  for (const auto &port : ports) {
    if ((port.chain_index != kInvalidProgramIndex) && (stream_chains.count(port.chain_index) != 0U)) {
      return true;
    }
  }
  return false;
}

std::unordered_set<uint32_t> CollectStreamChains(const ProgramInfo &program_info) {
  const auto &main = program_info.main;
  std::unordered_set<uint32_t> stream_chains;
  for (const auto &chain : program_info.chains) {
    if (chain.binding_kind == ChainBindingKind::kStream) {
      stream_chains.insert(chain.index);
    }
  }
  const auto is_stream_type = [](const Om2ValueType type) {
    return (type == Om2ValueType::kRtStreamTPtr) || (type == Om2ValueType::kTypedContinuousVectorRtStreamTPtr);
  };
  for (const auto *block : {&program_info.init, &main}) {
    for (const auto &kernel : block->kernels) {
      for (const auto *ports : {&kernel.inputs, &kernel.outputs}) {
        for (const auto &port : *ports) {
          if ((port.chain_index != kInvalidProgramIndex) && is_stream_type(port.value_type)) {
            stream_chains.insert(port.chain_index);
          }
        }
      }
      if ((kernel.kernel_type == "SyncStream") && !kernel.inputs.empty() &&
          (kernel.inputs[0U].chain_index != kInvalidProgramIndex)) {
        stream_chains.insert(kernel.inputs[0U].chain_index);
      }
    }
  }
  bool propagated = false;
  do {
    propagated = false;
    for (const auto *block : {&program_info.init, &main}) {
      for (const auto &kernel : block->kernels) {
        if (!TouchesStream(kernel.inputs, stream_chains)) {
          continue;
        }
        const bool forwards_stream =
            (kernel.kernel_type == "SplitRtStreams") || (kernel.kernel_type == "PointFromInputs") ||
            (kernel.kernel_type == "IdentityAddr") || (kernel.kernel_type == "IdentityShapeAndAddr");
        for (const auto &port : kernel.outputs) {
          if ((port.chain_index != kInvalidProgramIndex) && (forwards_stream || is_stream_type(port.value_type))) {
            propagated = stream_chains.insert(port.chain_index).second || propagated;
          }
        }
      }
    }
  } while (propagated);
  return stream_chains;
}

size_t ElideRedundantSyncStreams(ProgramBlock &main, const std::vector<size_t> &ref_count,
                                 const std::unordered_set<uint32_t> &stream_chains) {
  size_t elided_count = 0U;
  for (const auto &region : main.regions) {
    std::unordered_set<uint32_t> synced_stream_chains;
    for (const auto &step : region.steps) {
      if (step.kind != ProgramStepKind::kKernel) {
        synced_stream_chains.clear();
        continue;
      }
      auto &kernel = main.kernels[step.kernel_index];
      if (kernel.impl_type == KernelImplType::kEmptyImpl) {
        continue;
      }
      if (!kernel.is_custom_kernel && (kernel.kernel_type == "SyncStream")) {
        if ((kernel.impl_type != KernelImplType::kRunFuncImpl) || (kernel.inputs.size() != 1U) ||
            !kernel.outputs.empty() || (kernel.inputs[0U].chain_index == kInvalidProgramIndex)) {
          synced_stream_chains.clear();
          continue;
        }
        const auto stream_chain = kernel.inputs[0U].chain_index;
        if ((synced_stream_chains.count(stream_chain) != 0U) && (ref_count[step.kernel_index] == 1U)) {
          kernel.impl_type = KernelImplType::kEmptyImpl;
          kernel.code_builder.reset();
          ++elided_count;
        } else {
          synced_stream_chains.insert(stream_chain);
        }
        continue;
      }

      const auto *type = kernel.kernel_type.c_str();
      if (IsLaunchNode(type) || IsSubgraphCall(type) || ClassifyKernelTask(type, 1U) == ExecTaskType::LAUNCH) {
        synced_stream_chains.clear();
      }
      if (kernel.is_custom_kernel || ((kernel.impl_type == KernelImplType::kRunFuncImpl) &&
                                      (KernelRegistry::GetInstance().FindKernelInfo(kernel.kernel_type) == nullptr))) {
        synced_stream_chains.clear();
      }
      if (TouchesStream(kernel.inputs, stream_chains) || TouchesStream(kernel.outputs, stream_chains)) {
        synced_stream_chains.clear();
      }
    }
  }
  return elided_count;
}
}  // namespace

ge::Status SyncStreamElidePass::Run(ProgramInfo &program_info, const ProgramOptimizeOption &option, bool &changed) {
  changed = false;
  if (option.thread_num > 1U) {
    return ge::SUCCESS;
  }
  auto &main = program_info.main;
  // 1. Count references to Main kernels.
  std::vector<size_t> ref_count(main.kernels.size(), 0U);
  const auto status = CountMainKernelRefs(main, ref_count);
  if (status != ge::SUCCESS) {
    return status;
  }

  // 2. Collect and propagate stream chains to a fixed point.
  const auto stream_chains = CollectStreamChains(program_info);

  // 3. Elide redundant synchronization within each region.
  const auto elided_count = ElideRedundantSyncStreams(main, ref_count, stream_chains);
  changed = elided_count != 0U;
  GELOGI("[OM2][Pass][SyncStreamElide] Elided redundant SyncStream count=%zu", elided_count);
  return ge::SUCCESS;
}
}  // namespace om2
}  // namespace gert
