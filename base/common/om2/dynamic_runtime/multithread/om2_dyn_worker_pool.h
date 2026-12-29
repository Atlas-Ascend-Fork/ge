/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#ifndef OM2_DYN_WORKER_POOL_H_
#define OM2_DYN_WORKER_POOL_H_

#include "runtime/multithread/om2_dyn_multithread_schedule.h"
#include "runtime/om2_dyn_runtime_api.h"

// These existing provider entry points remain optional even under -fvisibility=hidden.
#define OM2_POOL_IMPORT __attribute__((weak, visibility("default")))
extern "C" OM2_POOL_IMPORT void *GeOm2CreateStaticWorkerPool(size_t, const uint32_t *);
extern "C" OM2_POOL_IMPORT uint32_t GeOm2RunStaticWorkerPool(void *, void *, uint32_t (*)(void *, size_t), void *);
extern "C" OM2_POOL_IMPORT uint32_t GeOm2RunStaticWorkerPoolWithSubmissionWait(void *, void *,
                                                                               uint32_t (*)(void *, uint64_t),
                                                                               uint32_t (*)(void *), void *);
extern "C" OM2_POOL_IMPORT void GeOm2DestroyStaticWorkerPool(void *);
#undef OM2_POOL_IMPORT

namespace om2 {
class OM2_PRIVATE WorkerPoolAdapter {
 public:
  using PlainEntry = uint32_t (*)(void *, size_t);
  using WideEntry = uint32_t (*)(void *, uint64_t);
  using SubmissionWait = uint32_t (*)(void *);
  WorkerPoolAdapter() = default;
  WorkerPoolAdapter(const WorkerPoolAdapter &) = delete;
  WorkerPoolAdapter &operator=(const WorkerPoolAdapter &) = delete;
  ~WorkerPoolAdapter() {
    Stop();
  }

  static bool ProbeLifecycle() {
    return GeOm2CreateStaticWorkerPool != nullptr && GeOm2DestroyStaticWorkerPool != nullptr;
  }
  static bool Probe(bool submissions) {
    return ProbeLifecycle() &&
           (submissions ? GeOm2RunStaticWorkerPoolWithSubmissionWait != nullptr : GeOm2RunStaticWorkerPool != nullptr);
  }
  bool Start(const std::vector<uint32_t> &types, bool submissions) {
    if (handle_ != nullptr || types.size() < 2U || types.size() > multithread::kMaxOm2Workers || !Probe(submissions)) {
      return false;
    }
    submissions_ = submissions;
    handle_ = GeOm2CreateStaticWorkerPool(types.size(), types.data());
    return handle_ != nullptr;
  }
  uint32_t Run(void *stream, PlainEntry plain, WideEntry wide, SubmissionWait wait, void *context) {
    if (handle_ == nullptr) {
      return UINT32_MAX;
    }
    return submissions_ ? GeOm2RunStaticWorkerPoolWithSubmissionWait(handle_, stream, wide, wait, context)
                        : GeOm2RunStaticWorkerPool(handle_, stream, plain, context);
  }
  bool Started() const {
    return handle_ != nullptr;
  }
  void Stop() {
    if (handle_ != nullptr) {
      GeOm2DestroyStaticWorkerPool(handle_);
      handle_ = nullptr;
    }
  }

 private:
  void *handle_{nullptr};
  bool submissions_{false};
};
}  // namespace om2
#endif  // OM2_DYN_WORKER_POOL_H_
