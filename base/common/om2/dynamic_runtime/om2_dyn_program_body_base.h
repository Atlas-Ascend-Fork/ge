/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_DYN_PROGRAM_BODY_BASE_H_
#define OM2_DYN_PROGRAM_BODY_BASE_H_

#include "runtime/om2_dyn_runtime_api.h"
#include "runtime/om2_dyn_common.h"
#include "exe_graph/runtime/kernel_context.h"
#include "graph/error_codes.h"

#include <array>
#include <limits>
#include <memory>
#include <type_traits>
#include <vector>

namespace om2 {
namespace {
constexpr aclError kOk = ACL_SUCCESS;
constexpr aclError kFailed = ACL_ERROR_FAILURE;
constexpr uint32_t kInitKernelPhase = 0U;
constexpr uint32_t kMainKernelPhase = 1U;
constexpr uint32_t kDeInitKernelPhase = 2U;

template <typename T, size_t N>
constexpr size_t ArraySize(const T (&)[N]) {
  return N;
}

inline aclError ToAclStatus(const ge::graphStatus status) {
  return status == ge::GRAPH_SUCCESS ? kOk : kFailed;
}

}  // namespace

// Tables supplies the model's static roots; Body supplies its execution methods.
template <typename Body, typename Tables>
class OM2_PRIVATE ProgramBodyBase {
 public:
  static constexpr Plan MakePlan(GeneratedArrayRef<OutputInitAction> output_actions, bool calibrate_tensor_padding) {
    return Plan{
        &Tables::kOm2Model,
        {Tables::kMainDirectRuns.empty() ? nullptr : Tables::kMainDirectRuns.data(), Tables::kMainDirectRuns.size()},
        {{Tables::kExecConstEntries.empty() ? nullptr : Tables::kExecConstEntries.data(),
          Tables::kExecConstEntries.size()},
         Tables::kExecConstTotalSize,
         Tables::kExecConstHash,
         Tables::kExecConstArenaSize},
        output_actions,
        {
            [](Runtime &runtime, const ExecView &view, Body *&exec) -> int32_t {
              auto candidate = std::make_unique<Body>(runtime, view);
              OM2_ASSERT_SUCCESS(candidate->InitExecCalls());
#if !OM2_MODEL_MULTITHREAD
              OM2_ASSERT_SUCCESS(candidate->InitMainDirectSteps());
#endif
              exec = candidate.release();
              return kOk;
            },
            [](Body &exec) -> int32_t { return exec.RunInitProgram(); },
            [](Body &exec, void *stream) -> int32_t {
              exec.run_stream_ = stream;
              const auto ret = exec.RunMainProgram();
              exec.run_stream_ = nullptr;
              return ret;
            },
            [](Body &exec) -> int32_t { return exec.RunDeInitProgram(); },
#if OM2_MODEL_MULTITHREAD
            [](Body &exec) -> int32_t { return exec.InitMainWorkerPool(); },
            [](Body &exec) { exec.DestroyMainWorkerPool(); },
#else
            [](Body &) -> int32_t { return kOk; },
            [](Body &) {},
#endif
            [](Body *exec) { delete exec; },
        },
        calibrate_tensor_padding};
  }

  ProgramBodyBase(Runtime &runtime, const ExecView &view)
      : runtime_(runtime),
        chains_(view.chains),
        tensor_padding_size_(view.tensor_padding),
        kernel_entries_{{{view.phase_entries[0], view.phase_counts[0]},
                         {view.phase_entries[1], view.phase_counts[1]},
                         {view.phase_entries[2], view.phase_counts[2]}}} {}

  Runtime &runtime_;
  gert::Chain *chains_;
  uint64_t tensor_padding_size_;
  std::array<GeneratedArrayRef<RunEntry>, 3U> kernel_entries_;
  void *run_stream_{nullptr};
  struct ExecCallDef {
    size_t chain_offset;    // Index of the first chain ID for this call in kExecCallChainIds.
    size_t chain_count;     // First-seen unique chain count; local chains occupy slots and aliases reuse slots.
    const char *node_name;  // Original node name or generated fused-group diagnostic name.
    bool trace;             // true for a single node; false for fused groups.
  };
  union alignas(gert::KernelContext) BoundArg {
    Body *self;                     // First slot in each call block: owning model body.
    const ExecCallDef *definition;  // Second slot in each call block: this call definition.
    gert::Chain *chain;  // Remaining slots: global chain pointers; local chains use stack objects during execution.
  };
  static_assert(std::is_trivial<BoundArg>::value, "Bound arguments must remain trivial");

  std::vector<BoundArg> bound_args_;

  aclError InitExecCalls() {
    bound_args_.resize(Self().kBoundArgCount);
    size_t chain_cursor = 0U;
    size_t arg_cursor = 0U;
    for (size_t i = 0U; i < Self().kExecCalls.size(); ++i) {
      const auto &call = Self().kExecCalls[i];
      if (call.chain_offset != chain_cursor || call.chain_count > Self().kExecCallChainIds.size() - chain_cursor ||
          arg_cursor > bound_args_.size() || 2U > bound_args_.size() - arg_cursor) {
        return kFailed;
      }
      const size_t remaining = bound_args_.size() - arg_cursor - 2U;
      if (call.chain_count > remaining) {
        return kFailed;
      }
      auto *const args = bound_args_.data() + arg_cursor;
      args[0U].self = static_cast<Body *>(this);
      args[1U].definition = &call;
      for (size_t j = 0U; j < call.chain_count; ++j) {
        const auto id = Self().kExecCallChainIds[call.chain_offset + j];
        if (id >= Tables::kOm2Model.chains.count) {
          return kFailed;
        }
        args[2U + j].chain = &chains_[id];
      }
      chain_cursor += call.chain_count;
      arg_cursor += 2U + call.chain_count;
    }
    if (chain_cursor != Self().kExecCallChainIds.size() || arg_cursor != bound_args_.size()) {
      return kFailed;
    }
    return kOk;
  }

  static aclError CheckBoundOpFailure(const BoundArg *args, aclError ret) {
    return LogOm2Failure(ret, args[1U].definition->node_name);
  }

  static void TraceBoundOp(const BoundArg *args) {
    const auto *name = args[1U].definition->node_name;
    if (args[1U].definition->trace) {
      OM2_LOGI("[KernelTrace][%s]", name);
    }
  }

  static ge::graphStatus EncodeBoundOpStatus(aclError ret) {
    static_assert(sizeof(ge::graphStatus) == sizeof(aclError) && sizeof(aclError) == sizeof(int32_t),
                  "Bound status must remain 32 bits");
    static_assert(std::is_unsigned<ge::graphStatus>::value && std::is_signed<aclError>::value,
                  "Bound status requires unsigned graphStatus and signed aclError");
    static_assert(ge::GRAPH_SUCCESS == 0U && ACL_SUCCESS == 0, "Bound success must be zero");
    return static_cast<ge::graphStatus>(ret);
  }

  static aclError DecodeBoundOpStatus(ge::graphStatus status) {
    constexpr auto max_signed = std::numeric_limits<aclError>::max();
    constexpr auto max_unsigned = std::numeric_limits<ge::graphStatus>::max();
    return status <= static_cast<ge::graphStatus>(max_signed) ? static_cast<aclError>(status)
                                                              : (-1 - static_cast<aclError>(max_unsigned - status));
  }

  aclError FinishBoundOp(const BoundArg *args, ge::graphStatus status) {
    const auto ret = DecodeBoundOpStatus(status);
    if (ret != kOk) {
      return CheckBoundOpFailure(args, ret);
    }
    if (runtime_.kernel_trace_enabled) {
      TraceBoundOp(args);
    }
    return kOk;
  }
#if !OM2_MODEL_MULTITHREAD
  struct DirectStep {
    RunKernelFunc fn{nullptr};          // Single registered or built-in entry point.
    gert::KernelContext *ctx{nullptr};  // Registered context or a bound-argument block.
  };
  static_assert(sizeof(DirectStep) == 16U, "DirectStep must remain two pointers");

  struct DirectStepMeta {
    uint32_t index{0U};  // Main kernel index, or 0x40000000 + fused-group index.
    uint8_t op{0U};      // 0=registered RunFunc, 1=built-in Exec_*; Empty steps are omitted.
  };
  struct DirectRunSlice {
    size_t offset;  // First entry in the flattened direct-step vector.
    size_t count;   // Number of executable steps in this schedule slice.
  };
  struct DirectImplDef {
    uint32_t index;    // Main kernel index, or 0x40000000 + fused-group index.
    uint32_t binding;  // Index of the first BoundArg for this call in bound_args_.
    RunKernelFunc fn;  // Shared built-in Exec_* entry point.
  };

  aclError InitMainDirectSteps() {
    const auto &entries = kernel_entries_[kMainKernelPhase];
    size_t step_count = 0U;
    for (const auto &run : Tables::kMainDirectRuns) {
      for (size_t i = 0U; i < run.sequence.size; ++i) {
        step_count += run.ops[i] != 2U;
      }
    }
    main_direct_steps_.reserve(step_count);
    main_direct_step_meta_.reserve(step_count);
    for (size_t run_id = 0U; run_id < Tables::kMainDirectRuns.size(); ++run_id) {
      const auto &run = Tables::kMainDirectRuns[run_id];
      const auto offset = main_direct_steps_.size();
      for (size_t i = 0U; i < run.sequence.size; ++i) {
        const auto op = run.ops[i];
        const auto index = run.sequence[i];
        auto original_index = index;
        if (op == 2U) {
          continue;
        }
        if (op == 0U) {
          if (index >= entries.size) {
            return kFailed;
          }
          const auto &entry = entries[index];
          if ((entry.fn == nullptr) || (entry.context == nullptr)) {
            return kFailed;
          }
          main_direct_steps_.push_back({entry.fn, entry.context});
        } else {
          if (index >= Self().kMainDirectImpls.size()) {
            return kFailed;
          }
          const auto &impl = Self().kMainDirectImpls[index];
          original_index = impl.index;
          if (impl.binding > bound_args_.size() || 2U > bound_args_.size() - impl.binding) {
            return kFailed;
          }
          auto *context = reinterpret_cast<gert::KernelContext *>(&bound_args_[impl.binding]);
          main_direct_steps_.push_back({impl.fn, context});
        }
        main_direct_step_meta_.push_back({original_index, op});
      }
      main_run_slices_[run_id] = {offset, main_direct_steps_.size() - offset};
    }
    return kOk;
  }

  static aclError LogDirectStepFailure(uint32_t index, aclError ret) {
    (void)std::fprintf(stderr, "[OM2][ProgramBody] RunKernel failed, phase=%u index=%u ret=%d\n", kMainKernelPhase,
                       index, static_cast<int32_t>(ret));
    return ret;
  }

  OM2_COLD_NOINLINE aclError HandleDirectStepFailure(size_t step_idx, ge::graphStatus status) const {
    const auto &meta = main_direct_step_meta_[step_idx];
    const auto ret = meta.op == 0U
                         ? ToAclStatus(status)
                         : CheckBoundOpFailure(reinterpret_cast<const BoundArg *>(main_direct_steps_[step_idx].ctx),
                                               DecodeBoundOpStatus(status));
    return LogDirectStepFailure(meta.index, ret);
  }

  OM2_COLD_NOINLINE aclError RunMainDirectStepsTrace(size_t offset, size_t count) {
    for (size_t i = 0U; i < count; ++i) {
      const auto &meta = main_direct_step_meta_[offset + i];
      if (meta.op == 0U) {
        const auto ret = RunKernel(kMainKernelPhase, meta.index);
        if (ret != kOk) {
          return LogDirectStepFailure(meta.index, ret);
        }
      } else {
        const auto &step = main_direct_steps_[offset + i];
        const auto status = step.fn(step.ctx);
        if (status != ge::GRAPH_SUCCESS) {
          return HandleDirectStepFailure(offset + i, status);
        }
        TraceBoundOp(reinterpret_cast<const BoundArg *>(step.ctx));
      }
    }
    return kOk;
  }

  aclError RunMainDirectSteps(size_t offset, size_t count) {
    if (count == 0U) {
      return kOk;
    }
    if (OM2_UNLIKELY(runtime_.kernel_trace_enabled)) {
      return RunMainDirectStepsTrace(offset, count);
    }
    const DirectStep *const steps = main_direct_steps_.data() + offset;
    for (size_t i = 0U; i < count; ++i) {
      const ge::graphStatus status = steps[i].fn(steps[i].ctx);
      if (OM2_UNLIKELY(status != ge::GRAPH_SUCCESS)) {
        return HandleDirectStepFailure(offset + i, status);
      }
    }
    return kOk;
  }

  std::vector<DirectStep> main_direct_steps_;
  std::vector<DirectStepMeta> main_direct_step_meta_;
  std::array<DirectRunSlice, Tables::kMainDirectRuns.size()> main_run_slices_{};

#endif

  aclError RunKernelImplDispatch(uint32_t, uint32_t) {
    return kFailed;
  }

  aclError RunLifecycleKernels(uint32_t phase, GeneratedArrayRef<KernelDef> kernels) {
    if (kernels.size > UINT32_MAX) {
      return kFailed;
    }
    for (uint32_t index = 0U; index < kernels.size; ++index) {
      const auto impl = kernels[index].impl_type;
      if (impl == kEmptyImpl) {
        continue;
      }
      const auto ret = impl == kRunFuncImpl   ? RunKernel(phase, index)
                       : impl == kCodegenImpl ? Self().RunKernelImplDispatch(phase, index)
                                              : kFailed;
      if (ret != kOk) {
        (void)std::fprintf(stderr, "[OM2][ProgramBody] RunKernel failed, phase=%u index=%u ret=%d\n", phase, index,
                           static_cast<int32_t>(ret));
        return ret;
      }
    }
    return kOk;
  }

  aclError RunKernelSequence(const uint32_t phase, const uint8_t *const ops, const uint32_t *const sequence,
                             const size_t count) {
    for (size_t index = 0U; index < count; ++index) {
      if (ops[index] == 2U) {
        continue;
      }
      const aclError ret =
          (ops[index] == 0U) ? RunKernel(phase, sequence[index]) : Self().RunKernelImplDispatch(phase, sequence[index]);
      if (ret != kOk) {
        (void)std::fprintf(stderr, "[OM2][ProgramBody] RunKernel failed, phase=%u index=%u ret=%d\n", phase,
                           sequence[index], static_cast<int32_t>(ret));
        return ret;
      }
    }
    return kOk;
  }

  aclError RunKernel(const uint32_t phase, const uint32_t kernel_index) {
    const auto &entry = kernel_entries_[phase][kernel_index];
    const auto &program = phase == kInitKernelPhase ? Tables::kOm2Model.program.init
                                                    : (phase == kMainKernelPhase ? Tables::kOm2Model.program.main
                                                                                 : Tables::kOm2Model.program.deinit);
    if (runtime_.kernel_trace_enabled) {
      OM2_LOGI("[KernelTrace][Begin][phase=%u][index=%u][%s][func=0x%llx][context=%p]", phase, kernel_index,
               program[kernel_index].execution_node_name,
               static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(entry.fn)),
               static_cast<void *>(entry.context));
    }
    const auto ret = ToAclStatus(entry.fn(entry.context));
    if ((ret == ACL_SUCCESS) && runtime_.kernel_trace_enabled) {
      OM2_LOGI("[KernelTrace][%s]", program[kernel_index].execution_node_name);
      TraceKernelDetails(&runtime_, program[kernel_index].execution_node_name, program[kernel_index].kernel_type,
                         entry.context);
    }
    return ret;
  }

 private:
  Body &Self() {
    return *static_cast<Body *>(this);
  }
};
}  // namespace om2
#endif  // OM2_DYN_PROGRAM_BODY_BASE_H_
