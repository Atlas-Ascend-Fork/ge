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
#include "mockcpp/mockcpp.hpp"
#include "securec.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <string>
#include <set>

#include "common/helper/om2/om2_utils.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "base/registry/op_impl_space_registry_v2.h"
#include "exe_graph/lowering/buffer_pool.h"
#include "common/om2/dynamic_codegen/prepare/model_desc_builder.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "stub/gert_runtime_stub.h"
#include "../../graph/load/om2_package_test_utils.h"
#include "../../../../common/om2_generated_model_runner.h"

#include "program_body_codegen_fixture.h"
#include "generated_so_fixture.h"

namespace gert {
namespace om2 {
namespace {
using program_body_fixture::LifecycleProgram;
using program_body_fixture::PartialInitFailureProbe;
using program_body_fixture::RegistryBindingProbe;
using program_body_fixture::RegistryBindingProgram;

// Observe only the borrowed handle; leave all other RTS behavior to the existing stub.
class BorrowedStreamObserver final : public ge::AclRuntimeStub {
 public:
  explicit BorrowedStreamObserver(const aclrtStream borrowed)
      : borrowed_(borrowed), previous_(ge::AclRuntimeStub::GetInstance()) {
    ge::AclRuntimeStub::Install(this);
  }
  ~BorrowedStreamObserver() override {
    ge::AclRuntimeStub::Install(previous_);
  }
  aclError aclrtDestroyStream(aclrtStream stream) override {
    if (stream == borrowed_) {
      ++borrowed_destroy_count;
      return ACL_SUCCESS;
    }
    return ge::AclRuntimeStub::aclrtDestroyStream(stream);
  }
  aclError aclrtDestroyStreamForce(aclrtStream stream) override {
    if (stream == borrowed_) {
      ++borrowed_destroy_count;
      return ACL_SUCCESS;
    }
    return ge::AclRuntimeStub::aclrtDestroyStreamForce(stream);
  }
  size_t borrowed_destroy_count = 0U;

 private:
  aclrtStream borrowed_;
  ge::AclRuntimeStub *previous_;
};

using ProgramBodyCodegenUT = ge::om2_test::DynamicPackageTest;

enum class CoreCall { kProcessDet, kContextDet, kCube, kVector, kUse, kMain, kUnuse, kSync };

class StreamCoreObserver final : public ge::AclRuntimeStub {
 public:
  struct Event {
    CoreCall call;
    aclrtStream stream;
    std::thread::id thread;
    int64_t value;
    aclError result;
  };

  StreamCoreObserver() {
    // AclRuntimeStub::Install is thread-local. Observe the real worker pool too.
    MOCKER(ge::AclRuntimeStub::GetInstance).stubs().will(returnValue(static_cast<ge::AclRuntimeStub *>(this)));
  }
  ~StreamCoreObserver() override {
    GlobalMockObject::reset();
  }
  aclError aclrtCreateStreamWithConfig(aclrtStream *stream, uint32_t priority, uint32_t flags) override {
    if (null_load_stream) {
      *stream = nullptr;
      return ACL_SUCCESS;
    }
    return ge::AclRuntimeStub::aclrtCreateStreamWithConfig(stream, priority, flags);
  }
  aclError aclrtSetStreamResLimit(aclrtStream stream, aclrtDevResLimitType type, uint32_t cores) override {
    const auto call = (type == ACL_RT_DEV_RES_CUBE_CORE) ? CoreCall::kCube : CoreCall::kVector;
    return Record(call, stream, cores);
  }
  aclError aclrtSetSysParamOpt(aclSysParamOpt opt, int64_t value) override {
    EXPECT_EQ(opt, ACL_OPT_DETERMINISTIC);
    return Record(CoreCall::kProcessDet, nullptr, value);
  }
  aclError aclrtCtxSetSysParamOpt(aclSysParamOpt opt, int64_t value) override {
    EXPECT_EQ(opt, ACL_OPT_DETERMINISTIC);
    return Record(CoreCall::kContextDet, nullptr, value);
  }
  std::pair<int64_t, int64_t> DeterministicLevels() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return {process_level_, context_level_};
  }
  aclError aclrtUseStreamResInCurrentThread(aclrtStream stream) override {
    return Record(CoreCall::kUse, stream);
  }
  aclError aclrtUnuseStreamResInCurrentThread(aclrtStream stream) override {
    return Record(CoreCall::kUnuse, stream);
  }
  aclError aclrtGetStreamAvailableNum(uint32_t *count) override {
    *count = 0U;
    return Record(CoreCall::kMain, nullptr);
  }
  aclError aclrtSynchronizeStreamWithTimeout(aclrtStream stream, int32_t) override {
    return Record(CoreCall::kSync, stream);
  }
  void Fail(CoreCall call, aclError result) {
    const std::lock_guard<std::mutex> lock(mutex_);
    failures_[call] = result;
  }
  void Reset() {
    const std::lock_guard<std::mutex> lock(mutex_);
    events_.clear();
    failures_.clear();
  }
  void FailWorkerUse(bool fail) {
    const std::lock_guard<std::mutex> lock(mutex_);
    fail_worker_use_ = fail;
  }
  void RecoverWorkerUse() {
    const std::lock_guard<std::mutex> lock(mutex_);
    events_.clear();
    fail_worker_use_ = false;
  }
  std::map<std::thread::id, std::vector<Event>> CallsByThread() {
    const std::lock_guard<std::mutex> lock(mutex_);
    std::map<std::thread::id, std::vector<Event>> threads;
    for (const auto &event : events_) {
      threads[event.thread].push_back(event);
    }
    return threads;
  }
  void ExpectEntry(aclrtStream stream, const std::vector<CoreCall> &expected) {
    const auto calls = CallsByThread()[entry];
    ASSERT_EQ(calls.size(), expected.size());
    size_t index = 0U;
    for (const auto call : expected) {
      const auto &event = calls[index++];
      EXPECT_EQ(event.call, call);
      const bool deterministic = (call == CoreCall::kProcessDet) || (call == CoreCall::kContextDet);
      EXPECT_EQ(event.stream, deterministic ? nullptr : stream);
      if (deterministic) {
        EXPECT_EQ(event.value, 2);
      }
      if (call == CoreCall::kCube || call == CoreCall::kVector) {
        EXPECT_EQ(event.value, call == CoreCall::kCube ? 10 : 20);
      }
    }
  }
  void ExpectCoreEntry(aclrtStream stream, const std::vector<CoreCall> &expected_core_calls) {
    std::vector<CoreCall> expected{CoreCall::kProcessDet, CoreCall::kContextDet};
    expected.insert(expected.end(), expected_core_calls.begin(), expected_core_calls.end());
    ExpectEntry(stream, expected);
  }
  const std::thread::id entry = std::this_thread::get_id();
  bool null_load_stream = false;

 private:
  aclError Record(CoreCall call, aclrtStream stream, int64_t value = 0) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto thread = std::this_thread::get_id();
    aclError result = ACL_SUCCESS;
    const auto failure = failures_.find(call);
    if (failure != failures_.end()) {
      result = failure->second;
    }
    if ((call == CoreCall::kUse) && (thread != entry) && fail_worker_use_) {
      result = ACL_ERROR_FAILURE;
    }
    if ((call == CoreCall::kUse) && (result == ACL_SUCCESS)) {
      bound_streams_[thread] = stream;
    } else if (call == CoreCall::kUnuse) {
      bound_streams_.erase(thread);
    } else if (call == CoreCall::kMain) {
      stream = bound_streams_[thread];
    }
    if (result == ACL_SUCCESS) {
      if (call == CoreCall::kProcessDet) {
        process_level_ = value;
      } else if (call == CoreCall::kContextDet) {
        context_level_ = value;
      }
    }
    events_.push_back({call, stream, thread, value, result});
    return result;
  }

  std::mutex mutex_;
  std::vector<Event> events_;
  std::map<std::thread::id, aclrtStream> bound_streams_;
  std::map<CoreCall, aclError> failures_;
  bool fail_worker_use_ = false;
  int64_t process_level_ = 0;
  int64_t context_level_ = 0;
};

void LoadStreamCoreModel(size_t threads, ge::om2_test::GeneratedModelRunner &runner) {
  const auto option = program_body_fixture::StreamCoreOption(threads);
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program_body_fixture::StreamCoreProgram(), option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelLoadConfig load;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, StreamCoreLimitsAreAppliedOnEveryRunAndUnboundBeforeSync) {
  // slow_test_limit = 5000
  StreamCoreObserver observer;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(1U, runner));
  const GertModelRunConfig run;
  aclrtStream sync_stream = nullptr;
  for (size_t i = 0U; i < 2U; ++i) {
    observer.Reset();
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    const auto calls = observer.CallsByThread()[observer.entry];
    ASSERT_EQ(calls.size(), 8U);
    ASSERT_NE(calls[2U].stream, nullptr);
    if (i == 0U) {
      sync_stream = calls[2U].stream;
    }
    observer.ExpectCoreEntry(sync_stream, {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kMain,
                                           CoreCall::kUnuse, CoreCall::kSync});
  }
  const auto stream1 = reinterpret_cast<aclrtStream>(0x123400U);
  const auto stream2 = reinterpret_cast<aclrtStream>(0x567800U);
  for (const auto stream : {stream1, stream1, stream2}) {
    observer.Reset();
    ASSERT_EQ(runner.RunAsync(stream, run), ACL_SUCCESS);
    observer.ExpectCoreEntry(stream,
                             {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kMain, CoreCall::kUnuse});
  }
}

TEST_F(ProgramBodyCodegenUT, StreamCoreLimitsAreSkippedOnInvalidRunOrFailedStreamBinding) {
  // slow_test_limit = 5000
  StreamCoreObserver observer;
  const auto stream = reinterpret_cast<aclrtStream>(0x123400U);
  {
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(1U, runner));
    observer.Reset();
    GertModelRunConfig invalid;
    invalid.struct_size = 0U;
    EXPECT_NE(runner.RunAsync(stream, invalid), ACL_SUCCESS);
    EXPECT_TRUE(observer.CallsByThread().empty());
  }
  // The stream stub can report successful creation without providing a load stream.
  // A valid asynchronous run then fails BindRunStream, after ParseRunConfig succeeds.
  observer.null_load_stream = true;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(1U, runner));
  observer.Reset();
  EXPECT_NE(runner.RunAsync(stream, GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_TRUE(observer.CallsByThread().empty());
}

void CheckStreamCoreBindingFailures(StreamCoreObserver &observer, ge::om2_test::GeneratedModelRunner &runner,
                                    const aclrtStream stream, const aclError injected_error) {
  const GertModelRunConfig run;
  const std::vector<std::pair<CoreCall, std::vector<CoreCall>>> binding_failures{
      {CoreCall::kCube, {CoreCall::kCube}},
      {CoreCall::kVector, {CoreCall::kCube, CoreCall::kVector}},
      {CoreCall::kUse, {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse}}};
  for (const auto &failure : binding_failures) {
    observer.Reset();
    observer.Fail(failure.first, injected_error);
    EXPECT_EQ(runner.RunAsync(stream, run), injected_error);
    observer.ExpectCoreEntry(stream, failure.second);
    observer.Reset();
    ASSERT_EQ(runner.RunAsync(stream, run), ACL_SUCCESS);
    observer.ExpectCoreEntry(stream,
                             {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kMain, CoreCall::kUnuse});
  }
}

TEST_F(ProgramBodyCodegenUT, StreamCoreLimitsPreserveRunErrorsAndRetryFromTheFirstSet) {
  // slow_test_limit = 5000
  constexpr aclError kInjected = 301001;
  constexpr aclError kMainError = 301002;
  GertRuntimeStub runtime_stub;
  auto &logs = runtime_stub.GetSlogStub();
  logs.SetLevel(DLOG_WARN);
  StreamCoreObserver observer;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(1U, runner));
  const GertModelRunConfig run;
  const auto stream = reinterpret_cast<aclrtStream>(0x123400U);
  ASSERT_NO_FATAL_FAILURE(CheckStreamCoreBindingFailures(observer, runner, stream, kInjected));
  for (const bool fail_main : {false, true}) {
    for (const bool fail_unuse : {false, true}) {
      observer.Reset();
      logs.Clear();
      if (fail_main) {
        observer.Fail(CoreCall::kMain, kMainError);
      }
      if (fail_unuse) {
        observer.Fail(CoreCall::kUnuse, kInjected);
      }
      EXPECT_EQ(runner.RunAsync(stream, run), fail_main ? kMainError : ACL_SUCCESS);
      observer.ExpectCoreEntry(stream,
                               {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kMain, CoreCall::kUnuse});
      const auto calls = observer.CallsByThread()[observer.entry];
      ASSERT_FALSE(calls.empty());
      EXPECT_EQ(calls.back().result, fail_unuse ? kInjected : ACL_SUCCESS);
      EXPECT_EQ(logs.CountLog(DLOG_WARN, "Failed to unbind stream resource limit in model entry thread"),
                fail_unuse ? 1 : 0);
    }
  }
  for (const bool fail_main : {false, true}) {
    observer.Reset();
    observer.Fail(CoreCall::kSync, kInjected);
    if (fail_main) {
      observer.Fail(CoreCall::kMain, kMainError);
    }
    EXPECT_EQ(runner.Run(run), fail_main ? kMainError : kInjected);
    const auto calls = observer.CallsByThread()[observer.entry];
    ASSERT_EQ(calls.size(), 8U);
    observer.ExpectCoreEntry(calls[2U].stream, {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kMain,
                                                CoreCall::kUnuse, CoreCall::kSync});
  }
}

using WorkerCallRecords = std::map<std::thread::id, std::vector<StreamCoreObserver::Event>>;

WorkerCallRecords WorkerCalls(StreamCoreObserver &observer) {
  auto calls = observer.CallsByThread();
  calls.erase(observer.entry);
  return calls;
}

bool WorkerMainRanOn(const WorkerCallRecords &calls, aclrtStream stream) {
  return std::any_of(calls.begin(), calls.end(), [stream](const auto &worker) {
    return std::any_of(worker.second.begin(), worker.second.end(), [stream](const auto &event) {
      return (event.call == CoreCall::kMain) && (event.stream == stream) && (event.result == ACL_SUCCESS);
    });
  });
}

std::vector<std::pair<CoreCall, aclrtStream>> WorkerBindings(const std::vector<StreamCoreObserver::Event> &calls) {
  std::vector<std::pair<CoreCall, aclrtStream>> bindings;
  for (const auto &event : calls) {
    if (event.call != CoreCall::kMain) {
      EXPECT_EQ(event.result, ACL_SUCCESS);
      bindings.emplace_back(event.call, event.stream);
    }
  }
  return bindings;
}

void RunOnWorkerStream(StreamCoreObserver &observer, ge::om2_test::GeneratedModelRunner &runner, aclrtStream stream) {
  observer.Reset();
  ASSERT_EQ(runner.RunAsync(stream, GertModelRunConfig{}), ACL_SUCCESS);
  observer.ExpectCoreEntry(stream, {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kUnuse});
  // Give idle lanes time to reach the pool's sleep point before switching streams.
  std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

void CheckWorkerBindingRecovery(StreamCoreObserver &observer, ge::om2_test::GeneratedModelRunner &runner,
                                const WorkerCallRecords &first, const aclrtStream stream1) {
  observer.FailWorkerUse(true);
  ASSERT_NO_FATAL_FAILURE(RunOnWorkerStream(observer, runner, stream1));
  const auto failed = WorkerCalls(observer);
  bool saw_failed_use = false;
  for (const auto &worker : failed) {
    EXPECT_EQ(first.count(worker.first), 1U);
    for (const auto &event : worker.second) {
      if (event.call == CoreCall::kUse) {
        EXPECT_EQ(event.stream, stream1);
        EXPECT_EQ(event.result, ACL_ERROR_FAILURE);
        saw_failed_use = true;
      }
    }
  }
  EXPECT_TRUE(saw_failed_use);
  EXPECT_TRUE(WorkerMainRanOn(failed, nullptr));

  // A retry before the next task is submitted is also a valid pool recovery.
  observer.RecoverWorkerUse();
  ASSERT_EQ(runner.RunAsync(stream1, GertModelRunConfig{}), ACL_SUCCESS);
  observer.ExpectCoreEntry(stream1, {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kUnuse});
  const auto recovered = WorkerCalls(observer);
  EXPECT_TRUE(WorkerMainRanOn(recovered, stream1));
  for (const auto &worker : first) {
    const auto current = recovered.find(worker.first);
    ASSERT_NE(current, recovered.end());
    EXPECT_EQ(WorkerBindings(current->second),
              (std::vector<std::pair<CoreCall, aclrtStream>>{{CoreCall::kUse, stream1}}));
  }
}

TEST_F(ProgramBodyCodegenUT, StreamCoreLimitWorkersReuseTheirOwnBindings) {
  // slow_test_limit = 5000
  StreamCoreObserver observer;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(3U, runner));
  const auto stream1 = reinterpret_cast<aclrtStream>(0x123400U);
  const auto stream2 = reinterpret_cast<aclrtStream>(0x567800U);
  ASSERT_NO_FATAL_FAILURE(RunOnWorkerStream(observer, runner, stream1));
  const auto first = WorkerCalls(observer);
  ASSERT_EQ(first.size(), 3U);
  EXPECT_TRUE(WorkerMainRanOn(first, stream1));
  for (const auto &worker : first) {
    EXPECT_EQ(WorkerBindings(worker.second),
              (std::vector<std::pair<CoreCall, aclrtStream>>{{CoreCall::kUse, stream1}}));
  }

  ASSERT_NO_FATAL_FAILURE(RunOnWorkerStream(observer, runner, stream1));
  const auto same = WorkerCalls(observer);
  ASSERT_EQ(same.size(), 1U);
  EXPECT_EQ(first.count(same.begin()->first), 1U);
  EXPECT_TRUE(WorkerBindings(same.begin()->second).empty());
  EXPECT_TRUE(WorkerMainRanOn(same, stream1));

  ASSERT_NO_FATAL_FAILURE(RunOnWorkerStream(observer, runner, stream2));
  const auto switched = WorkerCalls(observer);
  ASSERT_EQ(switched.size(), first.size());
  EXPECT_TRUE(WorkerMainRanOn(switched, stream2));
  const std::vector<std::pair<CoreCall, aclrtStream>> switch_bindings{{CoreCall::kUnuse, stream1},
                                                                      {CoreCall::kUse, stream2}};
  for (const auto &worker : first) {
    const auto current = switched.find(worker.first);
    ASSERT_NE(current, switched.end());
    EXPECT_EQ(WorkerBindings(current->second), switch_bindings);
  }

  ASSERT_NO_FATAL_FAILURE(CheckWorkerBindingRecovery(observer, runner, first, stream1));
}

TEST_F(ProgramBodyCodegenUT, DisabledStreamCoreLimitsOmitEntryResourceCalls) {
  const auto option = program_body_fixture::StreamCoreOption(3U, false);
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program_body_fixture::StreamCoreProgram(), option, generated), ge::SUCCESS);
  const auto source = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [&option](const auto &file) {
    return file.file_name != nullptr && option.source_file_name == file.file_name.get();
  });
  ASSERT_NE(source, generated.artifacts.end());
  ASSERT_NE(source->data, nullptr);
  ASSERT_GT(source->data_size, 0U);
  const std::string code(reinterpret_cast<const char *>(source->data.get()), source->data_size);
  EXPECT_EQ(code.find("aclrtSetStreamResLimit"), std::string::npos);
  EXPECT_EQ(code.find("aclrtUseStreamResInCurrentThread"), std::string::npos);
  EXPECT_EQ(code.find("aclrtUnuseStreamResInCurrentThread"), std::string::npos);
}

TEST_F(ProgramBodyCodegenUT, DeterministicLevelIsSetByTheEntryBeforeStreamLimits) {
  // slow_test_limit = 5000
  const auto stream = reinterpret_cast<aclrtStream>(0x123400U);
  for (const auto threads : {1U, 3U}) {
    SCOPED_TRACE(threads);
    StreamCoreObserver observer;
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(threads, runner));
    EXPECT_TRUE(observer.CallsByThread().empty());
    for (const bool async : {false, true, false, true}) {
      observer.Reset();
      const GertModelRunConfig run;
      ASSERT_EQ(async ? runner.RunAsync(stream, run) : runner.Run(run), ACL_SUCCESS);
      auto calls = observer.CallsByThread();
      const auto &entry = calls[observer.entry];
      ASSERT_GE(entry.size(), 3U);
      std::vector<CoreCall> expected{CoreCall::kProcessDet, CoreCall::kContextDet, CoreCall::kCube, CoreCall::kVector,
                                     CoreCall::kUse};
      if (threads == 1U) {
        expected.push_back(CoreCall::kMain);
      }
      expected.push_back(CoreCall::kUnuse);
      if (!async) {
        expected.push_back(CoreCall::kSync);
      }
      observer.ExpectEntry(async ? stream : entry[2U].stream, expected);
      calls.erase(observer.entry);
      size_t worker_main = 0U;
      for (const auto &worker : calls) {
        for (const auto &event : worker.second) {
          EXPECT_NE(event.call, CoreCall::kProcessDet);
          EXPECT_NE(event.call, CoreCall::kContextDet);
          worker_main += (event.call == CoreCall::kMain) ? 1U : 0U;
        }
      }
      EXPECT_EQ(worker_main, threads == 1U ? 0U : 1U);
      EXPECT_EQ(observer.DeterministicLevels(), (std::pair<int64_t, int64_t>{2, 2}));
    }
  }
}

TEST_F(ProgramBodyCodegenUT, DeterministicLevelFailuresStopTheRunWithoutRestoring) {
  // slow_test_limit = 5000
  constexpr aclError kInjected = 301001;
  const auto stream = reinterpret_cast<aclrtStream>(0x123400U);
  StreamCoreObserver observer;
  const GertModelRunConfig run;
  {
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(1U, runner));
    GertModelRunConfig invalid;
    invalid.struct_size = 0U;
    EXPECT_NE(runner.RunAsync(stream, invalid), ACL_SUCCESS);
    EXPECT_TRUE(observer.CallsByThread().empty());
    for (const auto failure : {CoreCall::kProcessDet, CoreCall::kContextDet, CoreCall::kCube, CoreCall::kMain}) {
      SCOPED_TRACE(static_cast<int>(failure));
      ASSERT_EQ(observer.aclrtSetSysParamOpt(ACL_OPT_DETERMINISTIC, 1), ACL_SUCCESS);
      ASSERT_EQ(observer.aclrtCtxSetSysParamOpt(ACL_OPT_DETERMINISTIC, 1), ACL_SUCCESS);
      observer.Reset();
      observer.Fail(failure, kInjected);
      EXPECT_EQ(runner.RunAsync(stream, run), kInjected);
      std::vector<CoreCall> expected{CoreCall::kProcessDet};
      if (failure != CoreCall::kProcessDet) {
        expected.push_back(CoreCall::kContextDet);
      }
      if ((failure == CoreCall::kCube) || (failure == CoreCall::kMain)) {
        expected.push_back(CoreCall::kCube);
      }
      if (failure == CoreCall::kMain) {
        expected.insert(expected.end(), {CoreCall::kVector, CoreCall::kUse, CoreCall::kMain, CoreCall::kUnuse});
      }
      observer.ExpectEntry(stream, expected);
      EXPECT_EQ(observer.DeterministicLevels(),
                (std::pair<int64_t, int64_t>{
                    failure == CoreCall::kProcessDet ? 1 : 2,
                    ((failure == CoreCall::kProcessDet) || (failure == CoreCall::kContextDet)) ? 1 : 2}));
      observer.Reset();
      ASSERT_EQ(runner.RunAsync(stream, run), ACL_SUCCESS);
      observer.ExpectEntry(stream, {CoreCall::kProcessDet, CoreCall::kContextDet, CoreCall::kCube, CoreCall::kVector,
                                    CoreCall::kUse, CoreCall::kMain, CoreCall::kUnuse});
    }
  }
  observer.Reset();
  observer.null_load_stream = true;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(1U, runner));
  EXPECT_NE(runner.RunAsync(stream, run), ACL_SUCCESS);
  EXPECT_TRUE(observer.CallsByThread().empty());
}

TEST_F(ProgramBodyCodegenUT, ExecConstGeneratedSoRestoresArenaAndRejectsInvalidBlobs) {
  ProgramInfo program;
  ASSERT_NO_FATAL_FAILURE(program_body_fixture::BuildExecConstProgram(program));

  ProgramBodyCodegenOption option;
  option.model_name = "exec_const_probe";
  option.interface_file_name = "exec_const_probe.h";
  option.source_file_name = "exec_const_probe.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);

  auto blob = program.exec_const_blob;
  GertModelDynamicLoadConfig dynamic;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  uintptr_t session = 0U;
  dynamic.rt_session = &session;
  const auto expect_load_failure = [&]() {
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    EXPECT_NE(runner.Load(load), ACL_SUCCESS);
  };

  ASSERT_NO_FATAL_FAILURE(expect_load_failure());
  dynamic.exec_const_size = blob.size();
  ASSERT_NO_FATAL_FAILURE(expect_load_failure());
  dynamic.exec_const_data = blob.data();
  dynamic.struct_size = 24U;
  ASSERT_NO_FATAL_FAILURE(expect_load_failure());
  dynamic.struct_size = sizeof(dynamic);
  --dynamic.exec_const_size;
  ASSERT_NO_FATAL_FAILURE(expect_load_failure());
  ++dynamic.exec_const_size;
  blob[0] ^= 1U;
  ASSERT_NO_FATAL_FAILURE(expect_load_failure());
  blob[0] ^= 1U;

  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  // The restored chains must own their values independently of the load buffer.
  ASSERT_EQ(memset_s(blob.data(), blob.size(), 0, blob.size()), EOK);
  GertModelRunConfig run;
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

// P-01/02/03: compile every real generated artifact, resolve the C ABI eagerly,
// and exercise one loaded model across four runs and one unload.
TEST_F(ProgramBodyCodegenUT, GeneratedSoPreservesLifecycleAndRebindsEachRunAllocator) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "lifecycle_probe";
  option.interface_file_name = "lifecycle_probe.h";
  option.source_file_name = "lifecycle_probe.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(LifecycleProgram(), option, generated), ge::SUCCESS);
  const std::set<std::string> expected_files{"lifecycle_probe.h", "lifecycle_probe.cpp",   "generated_program_assets.h",
                                             "om2_model_api.h",   "om2_model_api_utils.h", "register/kernel_registry.h",
                                             "Makefile"};
  std::set<std::string> actual_files;
  for (const auto &artifact : generated.artifacts) {
    ASSERT_NE(artifact.file_name, nullptr);
    EXPECT_TRUE(actual_files.emplace(artifact.file_name.get()).second);
  }
  EXPECT_EQ(actual_files, expected_files);
  gert::GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);
  ASSERT_GT(so.data_size, 0U);
  const auto artifact_directory = ge::EnvPath().GetOrCreateCaseTmpPath("ProgramBodyCodegenUT");
  std::ofstream saved_so(artifact_directory + "/lifecycle_probe.so", std::ios::binary);
  saved_so.write(reinterpret_cast<const char *>(so.data.get()), static_cast<std::streamsize>(so.data_size));
  ASSERT_TRUE(saved_so.good());
  saved_so.close();
  std::array<uintptr_t, 10U> events{};
  int load_allocator = 0;
  int allocator_a = 0;
  int allocator_b = 0;
  // The event storage and borrowed allocator identities outlive Unload and the runner.
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic_config;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic_config;
  dynamic_config.struct_size = 24U;  // Legacy dynamic config with no exec const fields.
  dynamic_config.rt_session = events.data();
  load.external_allocator = &load_allocator;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(events[0], 1U);
  EXPECT_EQ(events[3], reinterpret_cast<uintptr_t>(&load_allocator));
  GertModelRunConfig run;
  run.external_allocator = &allocator_a;
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  run.external_allocator = nullptr;
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  run.external_allocator = &allocator_b;
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  // Put the actual old prefix immediately before an inaccessible page. Reading the
  // absent allocator field would fault, even without AddressSanitizer.
  const long page_size = sysconf(_SC_PAGESIZE);
  ASSERT_GT(page_size, 0);
  void *mapping =
      mmap(nullptr, static_cast<size_t>(page_size) * 2U, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(mapping, MAP_FAILED);
  struct MappingGuard {
    void *address;
    size_t size;
    ~MappingGuard() {
      (void)munmap(address, size);
    }
  } mapping_guard{mapping, static_cast<size_t>(page_size) * 2U};
  ASSERT_EQ(mprotect(static_cast<char *>(mapping) + page_size, static_cast<size_t>(page_size), PROT_NONE), 0);
  constexpr size_t old_size = offsetof(GertModelRunConfig, external_allocator);
  run.struct_size = old_size;
  auto *old_config = reinterpret_cast<GertModelRunConfig *>(static_cast<char *>(mapping) + page_size - old_size);
  ASSERT_EQ(memcpy_s(old_config, old_size, &run, old_size), EOK);
  ASSERT_EQ(runner.Run(*old_config), ACL_SUCCESS);
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(events[0], 1U);
  EXPECT_EQ(events[1], 4U);
  EXPECT_EQ(events[2], 1U);
  EXPECT_EQ(events[4], reinterpret_cast<uintptr_t>(&allocator_a));
  EXPECT_EQ(events[5], 0U);
  EXPECT_EQ(events[6], reinterpret_cast<uintptr_t>(&allocator_b));
  EXPECT_EQ(events[7], 0U);
  EXPECT_EQ(events[8], 0U);  // Run cleanup must not restore the Load binding.
  EXPECT_EQ(events[9], 4U);  // Init resource survives every Run and is consumed by DeInit.
}
TEST_F(ProgramBodyCodegenUT, GeneratedLoadFailureReleasesPartialInitResourceExactlyOnce) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  auto program = LifecycleProgram();
  program.init.kernels[0].code_builder = std::make_shared<PartialInitFailureProbe>();
  ProgramBodyCodegenOption option;
  option.model_name = "partial_init_failure";
  option.interface_file_name = "partial_init_failure.h";
  option.source_file_name = "partial_init_failure.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  gert::GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);
  std::array<uintptr_t, 10U> events{};
  int borrowed_allocator = 0;
  int borrowed_stream_storage = 0;
  aclrtStream borrowed_stream = reinterpret_cast<aclrtStream>(&borrowed_stream_storage);
  BorrowedStreamObserver stream_observer(borrowed_stream);
  {
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    GertModelDynamicLoadConfig dynamic_config;
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic_config;
    dynamic_config.rt_session = events.data();
    load.external_allocator = &borrowed_allocator;
    // External Load stream binding is currently optional/ignored by pbody;
    // failure cleanup must still leave this caller-owned handle untouched.
    load.external_streams = &borrowed_stream;
    load.external_stream_num = 1U;
    EXPECT_NE(runner.Load(load), ACL_SUCCESS);
    EXPECT_EQ(events[0], 1U);
    EXPECT_EQ(events[1], 0U);
    EXPECT_EQ(events[2], 1U);
    GertModelRunConfig run;
    EXPECT_NE(runner.Run(run), ACL_SUCCESS);
  }
  EXPECT_EQ(events[2], 1U);  // Failed Load and destruction must not release the chain twice.
  EXPECT_EQ(stream_observer.borrowed_destroy_count, 0U);
}

// F-01 rejection boundaries: unsupported or recursive control flow must not
// produce a publishable set of artifacts, including when the caller had old data.
TEST_F(ProgramBodyCodegenUT, RejectsWhileAndRecursiveRegionsWithoutPublishingArtifacts) {
  ProgramBodyCodegenOption option;
  option.model_name = "invalid_control_flow";
  option.interface_file_name = "invalid_control_flow.h";
  option.source_file_name = "invalid_control_flow.cpp";
  option.makefile_file_name = "Makefile";
  for (const bool recursive : {false, true}) {
    auto program = LifecycleProgram();
    program.main.plan_type = ProgramPlanType::kStructuredTopological;
    auto &step = program.main.regions[0].steps[0];
    if (recursive) {
      step.kind = ProgramStepKind::kIf;
      step.if_info.selector_chain_index = 1U;
      step.if_info.selector_value_type = Om2ValueType::kUInt32T;
      step.condition_region_index = 0U;
    } else {
      step.kind = ProgramStepKind::kWhile;
    }
    ProgramBodyCodegenResult generated;
    generated.artifacts.emplace_back();
    EXPECT_NE(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    EXPECT_TRUE(generated.artifacts.empty());
  }
}

// Regression: a model that binds no space_registry chain directly still needs the default
// registry, because GetSpaceRegistry reads it back through model_desc. Without the indirect
// rule the generated body installed a null registry array and FindInferShapeFunc failed at
// Load with "input or output is nullptr".
TEST_F(ProgramBodyCodegenUT, ModelDescOnlyBindingResolvesDefaultSpaceRegistry) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  // The process registry is normally installed by the lowering path. Pin it here so the case
  // checks the generation rule rather than whatever this binary happens to have.
  auto previous = gert::DefaultOpImplSpaceRegistryV2::GetInstance().GetSpaceRegistry();
  auto pinned = std::make_shared<gert::OpImplSpaceRegistryV2>();
  ASSERT_EQ(gert::DefaultOpImplSpaceRegistryV2::GetInstance().SetSpaceRegistry(pinned), ge::GRAPH_SUCCESS);
  struct RegistryRestore {
    std::shared_ptr<gert::OpImplSpaceRegistryV2> previous;
    ~RegistryRestore() {
      if (previous != nullptr) {
        (void)gert::DefaultOpImplSpaceRegistryV2::GetInstance().SetSpaceRegistry(previous);
      } else {
        gert::DefaultOpImplSpaceRegistryV2::GetInstance().ClearSpaceRegistry();
      }
    }
  } registry_restore{previous};
  ProgramBodyCodegenOption option;
  option.model_name = "registry_indirect";
  option.interface_file_name = "registry_indirect.h";
  option.source_file_name = "registry_indirect.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(RegistryBindingProgram(false), option, generated), ge::SUCCESS);
  gert::GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);
  std::array<uintptr_t, 5U> events{};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic_config;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic_config;
  dynamic_config.rt_session = events.data();
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  GertModelRunConfig run;
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  // The probe records what Load bound, but only reads it from the Main kernel.
  EXPECT_NE(events[1], 0U);  // model_desc itself
  EXPECT_NE(events[2], 0U);  // registry array reachable through model_desc
  EXPECT_NE(events[3], 0U);  // default registry entry resolved without a direct binding
  EXPECT_EQ(events[4], 1U);
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
}

// The widened rule must not become a new loading requirement: a model that carries model_desc
// only, and whose kernels never read the registry, loads successfully even when the process
// default registry is absent.
TEST_F(ProgramBodyCodegenUT, ModelDescOnlyBindingDoesNotRequireDefaultSpaceRegistry) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  // A program that binds model_desc but never dereferences the registry through it.
  auto program = RegistryBindingProgram(false);
  program.main.kernels[0].code_builder = std::make_shared<RegistryBindingProbe>(false);
  ProgramBodyCodegenOption option;
  option.model_name = "registry_not_required";
  option.interface_file_name = "registry_not_required.h";
  option.source_file_name = "registry_not_required.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  gert::GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);
  const auto saved = gert::DefaultOpImplSpaceRegistryV2::GetInstance().GetSpaceRegistry();
  gert::DefaultOpImplSpaceRegistryV2::GetInstance().ClearSpaceRegistry();
  std::array<uintptr_t, 5U> events{};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic_config;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic_config;
  dynamic_config.rt_session = events.data();
  const auto load_ret = runner.Load(load);
  if (load_ret == ACL_SUCCESS) {
    GertModelRunConfig run;
    EXPECT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_EQ(events[4], 1U);
    (void)runner.Unload();
  }
  EXPECT_EQ(load_ret, ACL_SUCCESS) << "model_desc-only models must not require a process registry";
  // Restore the process registry for any later case in this binary.
  (void)gert::DefaultOpImplSpaceRegistryV2::GetInstance().SetSpaceRegistry(saved);
}

}  // namespace
}  // namespace om2
}  // namespace gert
