/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include <array>
#include <atomic>
#include <memory>
#include "core/executor/multi_thread_topological/executor/schedule/task/exec_task_type.h"
#include "stub/gert_runtime_stub.h"
#include "core/executor/multi_thread_topological/executor/schedule/scheduler/task_scheduler.h"
#include "kernel/memory/caching_mem_allocator.h"
#include "kernel/memory/l2_mem_pool.h"

extern "C" void *GeOm2CreateStaticWorkerPool(size_t count, const uint32_t *types);
extern "C" uint32_t GeOm2RunStaticWorkerPool(void *handle, void *stream, uint32_t (*func)(void *, size_t),
                                             void *opaque);
extern "C" uint32_t GeOm2RunStaticWorkerPoolWithSubmissionWait(void *pool, void *stream,
                                                               uint32_t (*run)(void *, uint64_t),
                                                               uint32_t (*wait_for_launch_submissions)(void *),
                                                               void *context);
extern "C" void GeOm2DestroyStaticWorkerPool(void *handle);

namespace gert {
namespace {
struct WorkerResults {
  std::array<std::atomic<size_t>, 3U> calls{};
  bool fail = false;
};

uint32_t RecordInvocation(void *opaque, size_t worker) {
  auto &results = *static_cast<WorkerResults *>(opaque);
  if (worker >= results.calls.size()) {
    return ge::GRAPH_PARAM_INVALID;
  }
  results.calls[worker].fetch_add(1U);
  return results.fail && worker == 1U ? ge::GRAPH_PARAM_INVALID : ge::GRAPH_SUCCESS;
}

TEST(Om2StaticWorkerPoolUT, ReusesAllWorkerKindsAndRecoversAfterCallbackFailure) {
  GertRuntimeStub stub;
  const uint32_t types[]{static_cast<uint32_t>(ExecTaskType::NORMAL), static_cast<uint32_t>(ExecTaskType::MEMORY),
                         static_cast<uint32_t>(ExecTaskType::LAUNCH)};
  std::unique_ptr<void, decltype(&GeOm2DestroyStaticWorkerPool)> pool(GeOm2CreateStaticWorkerPool(3U, types),
                                                                      GeOm2DestroyStaticWorkerPool);
  ASSERT_NE(pool, nullptr);
  WorkerResults results;
  int stream = 0;
  size_t runs = 0U;
  for (const bool fail : {false, true, false}) {
    results.fail = fail;
    EXPECT_EQ(GeOm2RunStaticWorkerPool(pool.get(), &stream, RecordInvocation, &results),
              fail ? ge::GRAPH_PARAM_INVALID : ge::GRAPH_SUCCESS);
    ++runs;
    for (const auto &count : results.calls) {
      EXPECT_EQ(count.load(), runs);
    }
  }
  EXPECT_NE(GeOm2RunStaticWorkerPool(pool.get(), nullptr, RecordInvocation, &results), ge::GRAPH_SUCCESS);
  EXPECT_NE(GeOm2RunStaticWorkerPool(pool.get(), &stream, nullptr, &results), ge::GRAPH_SUCCESS);
  for (const auto &count : results.calls) {
    EXPECT_EQ(count.load(), runs);
  }
}

TEST(Om2StaticWorkerPoolUT, RejectsInvalidCreationAndNullHandles) {
  const uint32_t normal[]{0U, 0U};
  const uint32_t invalid[]{0U, static_cast<uint32_t>(ExecTaskType::MAX)};
  struct InvalidPool {
    size_t count;
    const uint32_t *types;
  };
  for (const auto &item :
       {InvalidPool{0U, normal}, InvalidPool{1U, normal}, InvalidPool{2U, nullptr}, InvalidPool{2U, invalid}}) {
    std::unique_ptr<void, decltype(&GeOm2DestroyStaticWorkerPool)> pool(
        GeOm2CreateStaticWorkerPool(item.count, item.types), GeOm2DestroyStaticWorkerPool);
    EXPECT_EQ(pool, nullptr);
  }
  EXPECT_NE(GeOm2RunStaticWorkerPool(nullptr, nullptr, nullptr, nullptr), ge::GRAPH_SUCCESS);
  GeOm2DestroyStaticWorkerPool(nullptr);
}
TEST(Om2StaticWorkerPoolUT, ScopesSubmissionWaitToTheMemoryWorkerAndTheCurrentRun) {
  GertRuntimeStub stub;
  const uint32_t types[]{static_cast<uint32_t>(ExecTaskType::MEMORY), static_cast<uint32_t>(ExecTaskType::LAUNCH)};
  std::unique_ptr<void, decltype(&GeOm2DestroyStaticWorkerPool)> pool(GeOm2CreateStaticWorkerPool(2U, types),
                                                                      GeOm2DestroyStaticWorkerPool);
  ASSERT_NE(pool, nullptr);
  std::atomic<uint32_t> calls{0U};
  int stream = 0;
  const auto run = [](void *, uint64_t lane) -> uint32_t {
    const auto status = TaskScheduler::WaitForCurrentLaunchSubmissions();
    return lane == 0U || status == ge::SUCCESS ? status : ge::GRAPH_FAILED;
  };
  const auto wait = [](void *context) -> uint32_t {
    static_cast<std::atomic<uint32_t> *>(context)->fetch_add(1U);
    return ge::GRAPH_PARAM_INVALID;
  };
  EXPECT_EQ(GeOm2RunStaticWorkerPoolWithSubmissionWait(pool.get(), &stream, run, wait, &calls),
            ge::GRAPH_PARAM_INVALID);
  EXPECT_EQ(calls.load(), 1U);

  const auto check_scope_cleared = [](void *, size_t) -> uint32_t {
    return TaskScheduler::WaitForCurrentLaunchSubmissions();
  };
  EXPECT_EQ(GeOm2RunStaticWorkerPool(pool.get(), &stream, check_scope_cleared, nullptr), ge::SUCCESS);
  EXPECT_EQ(calls.load(), 1U);
  EXPECT_EQ(GeOm2RunStaticWorkerPoolWithSubmissionWait(nullptr, &stream, run, wait, &calls), ge::GRAPH_FAILED);
  EXPECT_EQ(GeOm2RunStaticWorkerPoolWithSubmissionWait(pool.get(), &stream, nullptr, wait, &calls), ge::GRAPH_FAILED);
  EXPECT_EQ(GeOm2RunStaticWorkerPoolWithSubmissionWait(pool.get(), &stream, run, nullptr, &calls), ge::GRAPH_FAILED);
  EXPECT_EQ(calls.load(), 1U);
}

TEST(Om2StaticWorkerPoolUT, UsesSubmissionWaitOnAllocatorSynchronizationAndSkipsItOnSuccessfulAllocation) {
  GertRuntimeStub stub;
  const uint32_t types[]{static_cast<uint32_t>(ExecTaskType::MEMORY), static_cast<uint32_t>(ExecTaskType::LAUNCH)};
  std::unique_ptr<void, decltype(&GeOm2DestroyStaticWorkerPool)> pool(GeOm2CreateStaticWorkerPool(2U, types),
                                                                      GeOm2DestroyStaticWorkerPool);
  ASSERT_NE(pool, nullptr);
  std::atomic<uint32_t> calls{0U};
  int stream = 0;
  const auto run = [](void *, uint64_t lane) -> uint32_t {
    if (lane != 0U) {
      return ge::SUCCESS;
    }
    memory::CachingMemAllocator l1(0U, RT_MEMORY_HBM);
    memory::L2MemPool l2(&l1, nullptr);
    for (auto *allocator : {static_cast<ge::Allocator *>(&l1), static_cast<ge::Allocator *>(&l2)}) {
      auto *memory = allocator->Malloc(1024U);
      if (memory == nullptr) {
        return ge::GRAPH_FAILED;
      }
      memory->Free();
    }
    if (l1.Synchronize() != ge::GRAPH_PARAM_INVALID || l2.Synchronize() != ge::GRAPH_PARAM_INVALID) {
      return ge::GRAPH_FAILED;
    }
    return ge::SUCCESS;
  };
  const auto wait = [](void *context) -> uint32_t {
    static_cast<std::atomic<uint32_t> *>(context)->fetch_add(1U);
    return ge::GRAPH_PARAM_INVALID;
  };
  EXPECT_EQ(GeOm2RunStaticWorkerPoolWithSubmissionWait(pool.get(), &stream, run, wait, &calls), ge::SUCCESS);
  EXPECT_EQ(calls.load(), 2U);
}
}  // namespace
}  // namespace gert
