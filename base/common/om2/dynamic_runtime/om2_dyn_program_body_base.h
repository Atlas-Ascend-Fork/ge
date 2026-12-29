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
#include "runtime/om2_dyn_diagnostics.h"
#include "exe_graph/runtime/kernel_context.h"
#include "graph/error_codes.h"

#include <algorithm>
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

// Each callback is shared by the serial and MT table roots of the same execution class.
template <typename Body, bool Trace>
struct OM2_PRIVATE BodyExecCallbacks {
  static int32_t Create(Runtime &runtime, const ExecView &view, Body *&exec) {
    auto candidate = std::make_unique<Body>(runtime, view);
    candidate->InitExecCalls();
    candidate->template InitSparseImpls<Trace>();
    OM2_ASSERT_SUCCESS(candidate->template InitMainDirectSteps<Trace>());
    exec = candidate.release();
    return kOk;
  }
  static int32_t Init(Body &exec) {
    return exec.template RunInitProgram<Trace>();
  }
  static int32_t Main(Body &exec, void *stream) {
    if constexpr (Trace) {
      exec.BeginTraceRound();
    }
    exec.run_stream_ = stream;
    const auto ret = exec.template RunMainProgram<Trace>();
    exec.run_stream_ = nullptr;
    return ret;
  }
  static int32_t DeInit(Body &exec) {
    return exec.template RunDeInitProgram<Trace>();
  }
};

template <typename Body>
struct OM2_PRIVATE BodyCommonCallbacks {
  static void Destroy(Body *exec) {
    delete exec;
  }
  static void Describe(Body &exec, const LoadSelection &choice) {
    exec.DescribeLoad(choice);
  }
};

template <typename Body, bool Trace>
constexpr ExecOps MakeBodyExecOps() {
  return {BodyExecCallbacks<Body, Trace>::Create,
          BodyExecCallbacks<Body, Trace>::Init,
          BodyExecCallbacks<Body, Trace>::Main,
          BodyExecCallbacks<Body, Trace>::DeInit,
          StartSerialExec,
          StopSerialExec,
          BodyCommonCallbacks<Body>::Destroy,
          BodyCommonCallbacks<Body>::Describe};
}

// Tables supplies the model's static roots; Body supplies its execution methods.
template <typename Body, typename Tables>
class OM2_PRIVATE ProgramBodyBase {
 public:
  template <bool Trace = false>
  static constexpr Plan MakePlan(GeneratedArrayRef<OutputInitAction> output_actions, bool calibrate_tensor_padding) {
    Plan plan{
        &Tables::kOm2Model,
        {Tables::kMainDirectRuns.empty() ? nullptr : Tables::kMainDirectRuns.data(), Tables::kMainDirectRuns.size()},
        {{Tables::kExecConstEntries.empty() ? nullptr : Tables::kExecConstEntries.data(),
          Tables::kExecConstEntries.size()},
         Tables::kExecConstTotalSize,
         Tables::kExecConstHash,
         Tables::kExecConstArenaSize},
        output_actions,
        MakeBodyExecOps<Body, Trace>(),
        calibrate_tensor_padding};
    plan.root_region = Tables::kRootRegion;
    return plan;
  }

  ProgramBodyBase(Runtime &runtime, const ExecView &view)
      : runtime_(runtime),
        chains_(view.chains),
        plan_(view.plan),
        model_(*view.plan->model),
        tensor_padding_size_(view.tensor_padding),
        kernel_entries_{{{view.phase_entries[0], view.phase_counts[0]},
                         {view.phase_entries[1], view.phase_counts[1]},
                         {view.phase_entries[2], view.phase_counts[2]}}} {}

  Runtime &runtime_;
  gert::Chain *chains_;
  const Plan *const plan_;
  const Om2ModelDef &model_;
  uint64_t tensor_padding_size_;
  std::array<GeneratedArrayRef<RunEntry>, 3U> kernel_entries_;
  void *run_stream_{nullptr};
  uint64_t trace_round_{0U};
  void BeginTraceRound() {
    ++trace_round_;
  }
  void TraceBranch(uint32_t region, uint32_t step, uint32_t selector, uint32_t value, uint32_t branch) const {
    TraceModelBranch(runtime_, trace_round_, region, step, selector, value, branch);
  }
  using ExecCallDef = ::om2::ExecCallDef;
  union alignas(gert::KernelContext) BoundArg {
    Body *self;                     // First slot in each call block: owning model body.
    const ExecCallDef *definition;  // Second slot in each call block: this call definition.
    gert::Chain *chain;  // Remaining slots: global chain pointers; local chains use stack objects during execution.
  };
  static_assert(std::is_trivial<BoundArg>::value, "Bound arguments must remain trivial");

  std::vector<BoundArg> bound_args_;

  BoundArg *CallArgs(size_t call_id) {
    const auto &call = plan_->bindings->calls[call_id];
    return bound_args_.data() + 2U * call_id + call.chain_offset;
  }

  void InitExecCalls() {
    const auto &bindings = *plan_->bindings;
    bound_args_.resize(bindings.arg_count);
    for (size_t i = 0U; i < bindings.calls.size; ++i) {
      const auto &call = bindings.calls[i];
      auto *args = CallArgs(i);
      args[0U].self = static_cast<Body *>(this);
      args[1U].definition = &call;
      for (size_t j = 0U; j < call.chain_count; ++j) {
        args[2U + j].chain = &chains_[bindings.chain_ids[call.chain_offset + j]];
      }
    }
  }

  static aclError CheckBoundOpFailure(const BoundArg *args, aclError ret) {
    return LogOm2Failure(ret, args[1U].definition->node_name);
  }

  void DescribeLoad(const LoadSelection &choice) const {
    DescribeSerialLoad(runtime_, choice);
  }

  void TraceKernel(uint32_t phase, uint32_t index, bool begin) const {
    TraceModelKernel(runtime_, model_, trace_round_, phase, index, begin);
  }

  static void TraceBoundMember(const BoundArg *args, size_t member, bool begin) {
    const auto &call = *args[1U].definition;
    const auto index = call.members.size == 0U ? call.kernel_index : call.members[member];
    static_cast<const Body *>(args[0U].self)->TraceKernel(call.phase, index, begin);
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
    return kOk;
  }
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
  using DirectImplDef = BoundImplDef;

  aclError AppendMainDirectStep(uint8_t op, uint32_t index, GeneratedArrayRef<RunEntry> entries,
                                GeneratedArrayRef<BoundImplDef> impls) {
    auto original_index = index;
    if (op == 0U) {
      const auto &entry = entries[index];
      if (entry.fn == nullptr || entry.context == nullptr) {
        return kFailed;
      }
      main_direct_steps_.push_back({entry.fn, entry.context});
    } else {
      const auto &impl = impls[index];
      original_index = impl.index;
      auto *context = reinterpret_cast<gert::KernelContext *>(CallArgs(impl.call_id));
      main_direct_steps_.push_back({impl.fn, context});
    }
    main_direct_step_meta_.push_back({original_index, op});
    return kOk;
  }

  template <bool Trace = false>
  aclError InitMainDirectSteps() {
    const auto &entries = kernel_entries_[kMainKernelPhase];
    const auto runs = plan_->direct_runs;
    const auto &bindings = *plan_->bindings;
    const auto impls = Trace ? bindings.debug_direct_impls : bindings.direct_impls;
    main_run_slices_.resize(runs.size);
    size_t step_count = 0U;
    for (const auto &run : runs) {
      step_count += run.sequence.size;
    }
    main_direct_steps_.reserve(step_count);
    main_direct_step_meta_.reserve(step_count);
    for (size_t run_id = 0U; run_id < runs.size; ++run_id) {
      const auto &run = runs[run_id];
      const auto offset = main_direct_steps_.size();
      for (size_t i = 0U; i < run.sequence.size; ++i) {
        const auto ret = AppendMainDirectStep(run.ops[i], run.sequence[i], entries, impls);
        if (ret != kOk) {
          return ret;
        }
      }
      main_run_slices_[run_id] = {offset, main_direct_steps_.size() - offset};
    }
    return kOk;
  }

  OM2_COLD_NOINLINE aclError HandleDirectStepFailure(size_t step_idx, ge::graphStatus status) const {
    const auto &meta = main_direct_step_meta_[step_idx];
    const auto ret = meta.op == 0U
                         ? ToAclStatus(status)
                         : CheckBoundOpFailure(reinterpret_cast<const BoundArg *>(main_direct_steps_[step_idx].ctx),
                                               DecodeBoundOpStatus(status));
    return LogOm2Failure(ret, kMainKernelPhase, meta.index);
  }

  OM2_COLD_NOINLINE aclError RunMainDirectStepsTrace(size_t offset, size_t count) {
    for (size_t i = 0U; i < count; ++i) {
      const auto &meta = main_direct_step_meta_[offset + i];
      if (meta.op == 0U) {
        const auto ret = RunKernel<true>(kMainKernelPhase, meta.index);
        if (ret != kOk) {
          return LogOm2Failure(ret, kMainKernelPhase, meta.index);
        }
      } else {
        const auto &step = main_direct_steps_[offset + i];
        const auto status = step.fn(step.ctx);
        if (status != ge::GRAPH_SUCCESS) {
          return HandleDirectStepFailure(offset + i, status);
        }
      }
    }
    return kOk;
  }

  template <bool Trace = false>
  aclError RunMainDirectSteps(size_t offset, size_t count) {
    if (count == 0U) {
      return kOk;
    }
    if constexpr (Trace) {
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
  std::vector<DirectRunSlice> main_run_slices_;

  // Only Load allocates these tables. Run keeps its original phase/kernel-ID direct access.
  std::array<std::vector<DirectStep>, 3U> bound_phase_impls_;

  void InitSparsePhase(size_t phase, KernelArrayRef kernels, GeneratedArrayRef<SparseImplDef> records,
                       GeneratedArrayRef<RunKernelFunc> functions) {
    if (records.size == 0U) {
      return;
    }
    auto &dense = bound_phase_impls_[phase];
    dense.resize(kernels.size, DirectStep{nullptr, nullptr});
    for (const auto &record : records) {
      dense[record.index] = {functions[record.function],
                             reinterpret_cast<gert::KernelContext *>(CallArgs(record.call_id))};
    }
  }

  template <bool Trace = false>
  void InitSparseImpls() {
    const auto &bindings = *plan_->bindings;
    const auto functions = Trace ? bindings.debug_functions : bindings.normal_functions;
    const auto &program = model_.program;
    const KernelArrayRef kernels[] = {program.init, program.main, program.deinit};
    for (size_t phase = 0U; phase < 3U; ++phase) {
      InitSparsePhase(phase, kernels[phase], bindings.phase_impls[phase], functions);
    }
  }

  template <bool Trace = false>
  aclError RunKernelImplDispatch(uint32_t phase, uint32_t index) {
    const auto &step = bound_phase_impls_[phase][index];
    return FinishBoundOp(reinterpret_cast<const BoundArg *>(step.ctx), step.fn(step.ctx));
  }

  template <bool Trace = false>
  aclError RunLifecycleKernels(uint32_t phase, KernelArrayRef kernels) {
    for (uint32_t index = 0U; index < kernels.size; ++index) {
      const auto impl = kernels[index].impl_type;
      if (impl == kEmptyImpl) {
        continue;
      }
      const auto ret = impl == kRunFuncImpl ? RunKernel<Trace>(phase, index)
                                            : Self().template RunKernelImplDispatch<Trace>(phase, index);
      if (ret != kOk) {
        return LogOm2Failure(ret, phase, index);
      }
    }
    return kOk;
  }

  template <bool Trace = false>
  aclError RunKernelSequence(const uint32_t phase, const uint8_t *const ops, const uint32_t *const sequence,
                             const size_t count) {
    for (size_t index = 0U; index < count; ++index) {
      if (ops[index] == 2U) {
        continue;
      }
      const aclError ret = (ops[index] == 0U) ? RunKernel<Trace>(phase, sequence[index])
                                              : Self().template RunKernelImplDispatch<Trace>(phase, sequence[index]);
      if (ret != kOk) {
        return LogOm2Failure(ret, phase, sequence[index]);
      }
    }
    return kOk;
  }

  template <bool Trace = false>
  aclError RunKernel(const uint32_t phase, const uint32_t kernel_index) {
    const auto &entry = kernel_entries_[phase][kernel_index];
    if constexpr (Trace) {
      TraceKernel(phase, kernel_index, true);
    }
    const auto ret = ToAclStatus(entry.fn(entry.context));
    if constexpr (Trace) {
      if (ret == kOk) {
        TraceKernel(phase, kernel_index, false);
        const KernelArrayRef phases[] = {model_.program.init, model_.program.main, model_.program.deinit};
        const auto &def = phases[phase][kernel_index];
        OM2_LOGI_SAMPLED("[KernelTrace][%s]", def.execution_node_name);
        TraceKernelDetails(&runtime_, def.execution_node_name, def.RegistryKey(), entry.context);
      }
    }
    return ret;
  }

 private:
  Body &Self() {
    return *static_cast<Body *>(this);
  }
  const Body &Self() const {
    return *static_cast<const Body *>(this);
  }
};
}  // namespace om2
#endif  // OM2_DYN_PROGRAM_BODY_BASE_H_
