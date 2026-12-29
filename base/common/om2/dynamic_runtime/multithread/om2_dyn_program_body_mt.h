/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_DYN_PROGRAM_BODY_MT_H_
#define OM2_DYN_PROGRAM_BODY_MT_H_

#include "runtime/om2_dyn_program_body_base.h"

#include <algorithm>
#include <atomic>
#include <thread>

#include "runtime/multithread/om2_dyn_worker_pool.h"

namespace om2 {

#if defined(OM2_MODEL_LOAD_MT)
// The selected schedule is owned by RuntimeImpl; only progress and selector slots are writable here.
template <typename Body, typename Tables>
class OM2_PRIVATE ProgramBodyLoadMtBase : public ProgramBodyBase<Body, Tables> {
 public:
  ProgramBodyLoadMtBase(Runtime &runtime, const ExecView &view)
      : ProgramBodyBase<Body, Tables>(runtime, view), schedule_(view.schedule) {}
  ~ProgramBodyLoadMtBase() {
    DestroyMainWorkerPool();
  }

  aclError InitMainWorkerPool() {
    if (pool_.Started() || schedule_ == nullptr || schedule_->worker_types.size() < 2U ||
        schedule_->worker_types.size() > multithread::kMaxOm2Workers) {
      return kFailed;
    }
    const auto n = schedule_->worker_types.size();
    progress_.reset(new (std::nothrow) Progress[n]);
    if (progress_ == nullptr) {
      return kFailed;
    }
    if (!schedule_->dispatches.empty()) {
      selected_.reset(new (std::nothrow) uint32_t[schedule_->dispatches.size()]);
      if (selected_ == nullptr) {
        return kFailed;
      }
    }
    return pool_.Start(schedule_->worker_types, schedule_->RequiresSubmissionWait()) ? kOk : kFailed;
  }
  void DestroyMainWorkerPool() {
    pool_.Stop();
  }

  // Called only under the INFO guard in Load, after Init synchronization and pool startup.
  void DescribeLoad(const LoadSelection &choice) {
    if (schedule_ == nullptr) {
      ProgramBodyBase<Body, Tables>::DescribeLoad(choice);
      return;
    }
    DescribeMultithreadLoad(this->runtime_, this->model_, choice, *schedule_);
  }

  void SetWorkerError(aclError error) {
    aclError expected = kOk;
    (void)error_.compare_exchange_strong(expected, error, std::memory_order_acq_rel);
  }
  aclError WaitLaneProgress(size_t lane, uint32_t target) {
    uint32_t spin = 0U;
    while (progress_[lane].value.load(std::memory_order_acquire) < target) {
      const auto error = error_.load(std::memory_order_relaxed);
      if (error != kOk) {
        return error;
      }
      if (++spin <= 256U) {
#if defined(__aarch64__)
        asm volatile("yield" ::: "memory");
#elif defined(__x86_64__)
        __builtin_ia32_pause();
#endif
      } else {
        std::this_thread::yield();
      }
    }
    return error_.load(std::memory_order_acquire);
  }
  static uint32_t WaitForMainLaunchSubmissions(void *opaque) {
    auto &body = *static_cast<Body *>(opaque);
    return static_cast<uint32_t>(body.WaitLaneProgress(body.schedule_->launch_worker_index, body.required_launch_));
  }

  template <bool Trace = false>
  aclError RunMtWorkers(void *stream) {
    if constexpr (Trace) {
      this->BeginTraceRound();
    }
    if (schedule_ == nullptr || progress_ == nullptr || !pool_.Started()) {
      return kFailed;
    }
    for (size_t lane = 0U; lane < schedule_->worker_types.size(); ++lane) {
      progress_[lane].value.store(0U, std::memory_order_relaxed);
    }
    for (size_t i = 0U; i < schedule_->dispatches.size(); ++i) {
      selected_[i] = multithread::kInvalidIndex;
    }
    error_.store(kOk, std::memory_order_release);
    required_launch_ = 0U;
    this->run_stream_ = stream;
    const auto pool_ret = static_cast<aclError>(pool_.Run(stream, &PlainEntry<Trace>, &WideEntry<Trace>,
                                                          &WaitForMainLaunchSubmissions, static_cast<Body *>(this)));
    this->run_stream_ = nullptr;
    const auto worker_ret = error_.load(std::memory_order_acquire);
    return worker_ret == kOk ? pool_ret : worker_ret;
  }

  template <bool Trace = false>
  aclError RunWorker(size_t lane) {
    return RunRows<Trace>(lane, schedule_->worker_offsets[lane], schedule_->worker_offsets[lane + 1U]);
  }
  template <bool Trace = false>
  static uint32_t PlainEntry(void *opaque, size_t lane) {
    return static_cast<uint32_t>(static_cast<Body *>(opaque)->template RunWorker<Trace>(lane));
  }
  template <bool Trace = false>
  static uint32_t WideEntry(void *opaque, uint64_t lane) {
    auto &body = *static_cast<Body *>(opaque);
    return static_cast<uint32_t>(body.template RunWorker<Trace>(static_cast<size_t>(lane)));
  }

  const multithread::MultiThreadSchedule *const schedule_;
  // Only MEMORY writes this counter, and its TLS submission callback reads on that same lane.
  uint32_t required_launch_{0U};

 private:
  struct alignas(64) Progress {
    std::atomic<uint32_t> value{0U};
  };
  WorkerPoolAdapter pool_;
  std::unique_ptr<Progress[]> progress_;
  std::unique_ptr<uint32_t[]> selected_;
  alignas(64) std::atomic<aclError> error_{kOk};

  Body &Self() {
    return *static_cast<Body *>(this);
  }
  template <bool Trace = false>
  aclError RunBranch(size_t dispatch, size_t lane) {
    const auto &d = schedule_->dispatches[dispatch];
    if (lane == d.selector_worker_index) {
      const auto condition = Self().template RunMtCondition<Trace>(d.root_step_index);
      if (condition != kOk) {
        return condition;
      }
      uint32_t value = 0U;
      if (Self().ReadMtSelector(d.root_step_index, value) != kOk) {
        return kFailed;
      }
      uint32_t selected = multithread::kInvalidIndex;
      for (uint32_t b = 0U; b < d.alternatives.count; ++b) {
        if (schedule_->alternatives[d.alternatives.offset + b].selector_value == value) {
          selected = b;
          break;
        }
      }
      if (selected == multithread::kInvalidIndex) {
        return kFailed;
      }
      if constexpr (Trace) {
        this->TraceBranch(this->plan_->root_region, d.root_step_index, d.selector_chain_index, value,
                          schedule_->alternatives[d.alternatives.offset + selected].region_index);
      }
      selected_[dispatch] = selected;
      progress_[lane].value.store(d.enter_progress, std::memory_order_release);
    } else {
      const auto ret = WaitLaneProgress(d.selector_worker_index, d.enter_progress);
      if (ret != kOk) {
        return ret;
      }
    }
    const size_t index = d.branch_offset_index + selected_[dispatch] * schedule_->worker_types.size() + lane;
    return RunRows<Trace>(lane, schedule_->branch_offsets[index], schedule_->branch_offsets[index + 1U]);
  }

  template <bool Trace>
  aclError RunRow(size_t lane, const multithread::ScheduleRow &row) {
    switch (row.op) {
      case multithread::ScheduleOp::kRunKernel:
        return this->template RunKernel<Trace>(kMainKernelPhase, row.a);
      case multithread::ScheduleOp::kRunKernelImpl:
        return Self().template RunKernelImplDispatch<Trace>(kMainKernelPhase, row.a);
      case multithread::ScheduleOp::kRunIsland:
        return Self().template RunMtIsland<Trace>(row.a);
      case multithread::ScheduleOp::kRunBranchDispatch:
        return RunBranch<Trace>(row.a, lane);
      default:
        return kFailed;
    }
  }

  template <bool Trace = false>
  aclError RunRows(size_t lane, size_t begin, size_t end) {
    for (size_t i = begin; i < end; ++i) {
      const auto &row = schedule_->rows[i];
      if (row.op == multithread::ScheduleOp::kWait) {
        const auto ret = WaitLaneProgress(row.a, row.b);
        if (ret != kOk) {
          return ret;
        }
        continue;  // b is a wait target and c is diagnostic; neither activates nor publishes progress.
      }
      auto ret = error_.load(std::memory_order_acquire);
      if (ret != kOk) {
        return ret;
      }
      const bool kernel =
          row.op == multithread::ScheduleOp::kRunKernel || row.op == multithread::ScheduleOp::kRunKernelImpl;
      ret = RunRow<Trace>(lane, row);
      if (ret != kOk) {
        SetWorkerError(ret);
        return ret;
      }
      if (kernel && row.b != 0U) {
        required_launch_ = std::max(required_launch_, row.b);
      }
      if (row.c != 0U) {
        progress_[lane].value.store(row.c, std::memory_order_release);
      }
    }
    return kOk;
  }
};
#endif  // OM2_MODEL_LOAD_MT

}  // namespace om2
#endif  // OM2_DYN_PROGRAM_BODY_MT_H_
