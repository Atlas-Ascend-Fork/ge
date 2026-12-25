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

extern "C" void *GeOm2CreateStaticWorkerPool(size_t worker_count, const uint32_t *worker_types);
extern "C" uint32_t GeOm2RunStaticWorkerPool(void *handle, void *stream, uint32_t (*func)(void *, size_t),
                                             void *opaque);
extern "C" uint32_t GeOm2RunStaticWorkerPoolWithSubmissionWait(void *pool, void *stream,
                                                               uint32_t (*run)(void *, uint64_t),
                                                               uint32_t (*wait_for_launch_submissions)(void *),
                                                               void *context);
extern "C" void GeOm2DestroyStaticWorkerPool(void *handle);

namespace om2 {

template <typename Body, typename Tables>
class OM2_PRIVATE ProgramBodyMtBase : public ProgramBodyBase<Body, Tables> {
 public:
  using ProgramBodyBase<Body, Tables>::ProgramBodyBase;
  enum class MtOp : uint32_t {
    kWait = 0U,
    kRunKernel = 1U,
    kRunIsland = 2U,
    kRunKernelImpl = 3U,
    kRunBranchDispatch = 4U
  };
  struct MtRow {
    MtOp op;
    uint32_t a;
    uint32_t b;
    uint32_t c;
  };

  void SetWorkerError(const aclError error) {
    aclError expected = kOk;
    (void)worker_error_.value.compare_exchange_strong(expected, error, std::memory_order_acq_rel);
  }

  // Shared wait helper: spins until lane reaches progress. unit_id high bit marks islands.
  // Defined once so per-wait call sites stay one line; keeps the generated so small.
  aclError WaitLaneProgress(const size_t lane, const uint32_t progress, const uint32_t unit_id) {
    uint32_t spin = 0U;
    while (worker_progress_[lane].value.load(std::memory_order_acquire) < progress) {
      const aclError wait_error = worker_error_.value.load(std::memory_order_relaxed);
      if (wait_error != kOk) {
        OM2_LOGI(
            "[KernelTrace][WaitAbort][unit=%u][island=%s][waiting_lane=%zu]"
            "[need_progress=%u][got_progress=%u][error=%d]",
            unit_id & ~(1U << 31), (unit_id & (1U << 31)) != 0U ? "yes" : "no", lane, progress,
            worker_progress_[lane].value.load(std::memory_order_acquire), static_cast<int32_t>(wait_error));
        return wait_error;
      }
      if ((++spin & ((1U << 26) - 1U)) == 0U) {
        OM2_LOGI(
            "[KernelTrace][WaitStuck][unit=%u][island=%s][waiting_lane=%zu]"
            "[need_progress=%u][got_progress=%u]",
            unit_id & ~(1U << 31), (unit_id & (1U << 31)) != 0U ? "yes" : "no", lane, progress,
            worker_progress_[lane].value.load(std::memory_order_acquire));
      }
      if (spin <= 256U) {
#if defined(__aarch64__)
        asm volatile("yield" ::: "memory");
#elif defined(__x86_64__)
        __builtin_ia32_pause();
#endif
      } else {
        std::this_thread::yield();
      }
    }
    return kOk;
  }

#if defined(OM2_MODEL_MT_SUBMISSIONS)
  static uint32_t WaitForMainLaunchSubmissions(void *opaque) {
    auto &body = *static_cast<Body *>(opaque);
    const auto ret = body.WaitLaneProgress(Tables::kMainLaunchWorkerIndex, body.required_launch_progress_, 0U);
    return static_cast<uint32_t>(ret == kOk ? body.worker_error_.value.load(std::memory_order_acquire) : ret);
  }
#endif

  aclError RunMainWorkerSteps(const size_t worker_lane, const MtRow *const begin, const MtRow *const end) {
    for (const MtRow *step = begin; step != end; ++step) {
      if (step->op == MtOp::kWait) {
        const aclError wait_ret = WaitLaneProgress(step->a, step->b, step->c);
        if (wait_ret != kOk) {
          return wait_ret;
        }
        continue;
      }
      const aclError prior_error = worker_error_.value.load(std::memory_order_relaxed);
      if (prior_error != kOk) {
        return prior_error;
      }
      aclError kernel_ret = kOk;
      if (step->op == MtOp::kRunKernel) {
        kernel_ret = this->RunKernel(kMainKernelPhase, step->a);
      } else if (step->op == MtOp::kRunIsland) {
        kernel_ret = Self().RunMainIsland(step->a);
#if defined(OM2_MODEL_MT_BRANCHES)
      } else if (step->op == MtOp::kRunBranchDispatch) {
        kernel_ret = Self().RunMainBranch(step->a, worker_lane);
#endif
      } else if (step->op == MtOp::kRunKernelImpl) {
        kernel_ret = Self().RunKernelImplDispatch(kMainKernelPhase, step->a);
      } else {
        kernel_ret = kFailed;
      }
      if (kernel_ret != kOk) {
        SetWorkerError(kernel_ret);
        return kernel_ret;
      }
#if defined(OM2_MODEL_MT_SUBMISSIONS)
      if (step->b != 0U) {
        required_launch_progress_ = std::max(required_launch_progress_, step->b);
      }
#endif
      if (step->c != 0U) {
        worker_progress_[worker_lane].value.store(step->c, std::memory_order_release);
      }
    }
    return kOk;
  }

  aclError RunMainWorker(const size_t worker_index) {
    if (worker_index >= Tables::kMainWorkerCount) {
      return kFailed;
    }
    return RunMainWorkerSteps(worker_index, Self().kWmtRows + Self().kWmtWorkerOffsets[worker_index],
                              Self().kWmtRows + Self().kWmtWorkerOffsets[worker_index + 1U]);
  }

  static uint32_t RunMainWorkerEntry(void *const opaque,
#if defined(OM2_MODEL_MT_SUBMISSIONS)
                                     const uint64_t worker_index) {
#else
                                     const size_t worker_index) {
#endif
    if (opaque == nullptr) {
      return static_cast<uint32_t>(kFailed);
    }
    return static_cast<uint32_t>(static_cast<Body *>(opaque)->RunMainWorker(worker_index));
  }

  aclError InitMainWorkerPool() {
    if (worker_pool_ != nullptr) {
      return kFailed;
    }
    worker_pool_ = GeOm2CreateStaticWorkerPool(ArraySize(Tables::kMainWorkerTypes), Tables::kMainWorkerTypes);
    if (worker_pool_ == nullptr) {
      return kFailed;
    }
    OM2_LOGI("[OM2][ProgramBody] Main execution mode=static_multithread, worker_count=%zu", Tables::kMainWorkerCount);
    return kOk;
  }

  void DestroyMainWorkerPool() {
    GeOm2DestroyStaticWorkerPool(worker_pool_);
    worker_pool_ = nullptr;
  }

  aclError RunMainWorkers() {
    for (auto &progress : worker_progress_) {
      progress.value.store(0U, std::memory_order_relaxed);
    }
    worker_error_.value.store(kOk, std::memory_order_release);
#if defined(OM2_MODEL_MT_BRANCHES)
    selected_branch_.fill(kInvalidBranchIndex);
#endif
#if defined(OM2_MODEL_MT_SUBMISSIONS)
    required_launch_progress_ = 0U;
    const aclError pool_ret = static_cast<aclError>(
        GeOm2RunStaticWorkerPoolWithSubmissionWait(worker_pool_, this->run_stream_, &RunMainWorkerEntry,
                                                   &WaitForMainLaunchSubmissions, static_cast<Body *>(this)));
#else
    const aclError pool_ret = static_cast<aclError>(
        GeOm2RunStaticWorkerPool(worker_pool_, this->run_stream_, &RunMainWorkerEntry, static_cast<Body *>(this)));
#endif
    const aclError worker_ret = worker_error_.value.load(std::memory_order_acquire);
    const aclError final_ret = worker_ret == kOk ? pool_ret : worker_ret;
    if (final_ret != kOk) {
      OM2_LOGI("[KernelTrace][RunMainWorkersFail][ret=%d][worker_error=%d]", static_cast<int32_t>(final_ret),
               static_cast<int32_t>(worker_ret));
      for (size_t lane = 0U; lane < worker_progress_.size(); ++lane) {
        OM2_LOGI("[KernelTrace][LaneState][lane=%zu][progress=%u]", lane,
                 worker_progress_[lane].value.load(std::memory_order_acquire));
      }
    }
    return final_ret;
  }

  void *worker_pool_{nullptr};
  struct alignas(64) AlignedWorkerProgress {
    std::atomic<uint32_t> value{0U};
  };
  struct alignas(64) AlignedWorkerError {
    std::atomic<aclError> value{kOk};
  };
  std::array<AlignedWorkerProgress, Tables::kMainWorkerCount> worker_progress_{};
  AlignedWorkerError worker_error_{};
#if defined(OM2_MODEL_MT_BRANCHES)
  static constexpr uint32_t kInvalidBranchIndex = 0xFFFFFFFFU;
  std::array<uint32_t, Tables::kMainBranchCount> selected_branch_{};
#endif
#if defined(OM2_MODEL_MT_SUBMISSIONS)
  uint32_t required_launch_progress_{0U};
#endif

 private:
  Body &Self() {
    return *static_cast<Body *>(this);
  }
};
}  // namespace om2
#endif  // OM2_DYN_PROGRAM_BODY_MT_H_
