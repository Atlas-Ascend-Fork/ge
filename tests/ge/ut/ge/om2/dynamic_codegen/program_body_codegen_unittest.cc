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
#include <dlfcn.h>
#include <fstream>
#include <map>
#include <mutex>
#include <regex>
#include <sstream>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <string>
#include <set>

#include "common/helper/om2/om2_utils.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/engine/aicore/resolve_func_handle_kernel_code_builder.h"
#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "base/registry/op_impl_space_registry_v2.h"
#include "exe_graph/lowering/buffer_pool.h"
#include "exe_graph/runtime/kernel_context.h"
#include "register/kernel_registry.h"
#include "common/om2/dynamic_codegen/prepare/model_desc_builder.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "stub/gert_runtime_stub.h"
#include "graph/custom_op_factory.h"
#include "../../graph/load/om2_package_test_utils.h"
#include "../../../../common/om2_generated_model_runner.h"

#include "program_body_codegen_fixture.h"
#include "common/om2/dynamic_codegen/exec_emitter.h"
#include "common/om2/dynamic_codegen/plan_emitter.h"
#include "generated_so_fixture.h"

namespace gert {
namespace om2 {
namespace {
ge::graphStatus RunStreamCoreProbe(KernelContext *) {
  uint32_t count = 0U;
  return aclrtGetStreamAvailableNum(&count) == ACL_SUCCESS ? ge::GRAPH_SUCCESS : ge::GRAPH_FAILED;
}
REGISTER_KERNEL(Om2TestStreamCoreProbe).RunFunc(RunStreamCoreProbe);

REGISTER_KERNEL(Om2TestLifecycleInit).RunFunc(program_body_fixture::LifecycleInit);
REGISTER_KERNEL(Om2TestLifecycleMain).RunFunc(program_body_fixture::LifecycleMain);
REGISTER_KERNEL(Om2TestLifecycleDeinit).RunFunc(program_body_fixture::LifecycleDeinit);
REGISTER_KERNEL(Om2TestPartialInitFailure).RunFunc(program_body_fixture::PartialInitFailure);
REGISTER_KERNEL(Om2TestReadModelRegistry).RunFunc(program_body_fixture::ReadModelRegistry);
REGISTER_KERNEL(Om2TestReadRegistryValue).RunFunc(program_body_fixture::ReadRegistryValue);
REGISTER_KERNEL(Om2TestExecConst).RunFunc(program_body_fixture::CheckExecConst);

using program_body_fixture::LifecycleProgram;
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
  // A valid asynchronous run then fails BindRunStream, after ValidateRunConfig succeeds.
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
    if (failure.first == CoreCall::kUse) {
      const auto calls = observer.CallsByThread()[observer.entry];
      EXPECT_EQ(
          std::count_if(calls.begin(), calls.end(), [](const auto &call) { return call.call == CoreCall::kUnuse; }), 0);
    }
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
      EXPECT_EQ(runner.RunAsync(stream, run), fail_main ? ACL_ERROR_FAILURE : ACL_SUCCESS);
      observer.ExpectCoreEntry(stream,
                               {CoreCall::kCube, CoreCall::kVector, CoreCall::kUse, CoreCall::kMain, CoreCall::kUnuse});
      const auto calls = observer.CallsByThread()[observer.entry];
      ASSERT_FALSE(calls.empty());
      EXPECT_EQ(calls.back().result, fail_unuse ? kInjected : ACL_SUCCESS);
      ASSERT_GE(calls.size(), 6U);
      EXPECT_EQ(calls[calls.size() - 2U].result, fail_main ? kMainError : ACL_SUCCESS);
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
    EXPECT_EQ(runner.Run(run), fail_main ? ACL_ERROR_FAILURE : kInjected);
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

std::string OutputArtifactText(const ProgramBodyCodegenResult &generated, const std::string &name) {
  for (const auto &artifact : generated.artifacts) {
    if (name == GertGetStr(artifact.file_name)) {
      return {reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size};
    }
  }
  ADD_FAILURE() << "Missing generated artifact " << name;
  return {};
}

TEST_F(ProgramBodyCodegenUT, DisabledStreamCoreLimitsOmitEntryResourceCalls) {
  const std::pair<const char *, const char *> values[] = {{"OM2_RUNTIME_DETERMINISTIC_LEVEL", "2LL"},
                                                          {"OM2_RUNTIME_CUBE_CORES", "10U"},
                                                          {"OM2_RUNTIME_VECTOR_CORES", "20U"}};
  for (const bool enabled : {false, true}) {
    const auto option = program_body_fixture::StreamCoreOption(3U, enabled);
    ProgramBodyCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program_body_fixture::StreamCoreProgram(), option, generated), ge::SUCCESS);
    const auto model = OutputArtifactText(generated, option.source_file_name);
    const auto runtime = OutputArtifactText(generated, "runtime/om2_dyn_runtime.cc");
    const auto internal = OutputArtifactText(generated, "runtime/om2_dyn_runtime_internal.h");
    ASSERT_FALSE(model.empty());
    ASSERT_FALSE(runtime.empty());
    ASSERT_FALSE(internal.empty());
    for (const auto *api : {"aclrtSetStreamResLimit", "aclrtUseStreamResInCurrentThread",
                            "aclrtUnuseStreamResInCurrentThread", "aclrtSetSysParamOpt", "aclrtCtxSetSysParamOpt"}) {
      EXPECT_EQ(model.find(api), std::string::npos);
      EXPECT_NE(runtime.find(api), std::string::npos);
    }
    EXPECT_NE(runtime.find("#include \"runtime/om2_dyn_runtime_internal.h\""), std::string::npos);
    for (const auto &value : values) {
      const auto macro = std::string("#define ") + value.first + " ";
      EXPECT_EQ(runtime.find(macro), std::string::npos);
      if (enabled) {
        EXPECT_NE(internal.find(macro + value.second + "\n"), std::string::npos);
      } else {
        EXPECT_EQ(internal.find(macro), std::string::npos);
      }
    }
  }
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
      EXPECT_EQ(runner.RunAsync(stream, run), failure == CoreCall::kMain ? ACL_ERROR_FAILURE : kInjected);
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

TEST_F(ProgramBodyCodegenUT, MultithreadHeadersAndAssemblyAreDemandDriven) {
  // slow_test_limit = 10000
  // Compiles a real multithread model SO to validate generated dependencies.
  auto program = LifecycleProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopologicalPriority;
  ProgramBodyCodegenOption option;
  option.model_name = "mt_dependencies";
  option.source_file_name = "mt_dependencies.cpp";
  option.makefile_file_name = "Makefile";
  option.thread_num = 3U;
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  const auto runtime = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [](const auto &artifact) {
    return std::string_view(GertGetStr(artifact.file_name)) == "runtime/om2_dyn_runtime.cc";
  });
  ASSERT_NE(runtime, generated.artifacts.end());
  const std::string_view source(reinterpret_cast<const char *>(runtime->data.get()), runtime->data_size);
  const auto internal = OutputArtifactText(generated, "runtime/om2_dyn_runtime_internal.h");
  ASSERT_FALSE(internal.empty());
  EXPECT_EQ(internal.find("#define OM2_RUNTIME_MODEL_BUFFER"), std::string::npos);
  EXPECT_EQ(source.find("#define OM2_RUNTIME_MODEL_BUFFER"), std::string_view::npos);
  EXPECT_EQ(source.find("#include \"runtime/om2_dyn_program_body_mt.h\""), std::string_view::npos);
  const auto body = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [&](const auto &artifact) {
    return GertGetStr(artifact.file_name) == option.source_file_name;
  });
  ASSERT_NE(body, generated.artifacts.end());
  EXPECT_NE(std::string_view(reinterpret_cast<const char *>(body->data.get()), body->data_size)
                .find("#include \"runtime/om2_dyn_program_body_mt.h\""),
            std::string_view::npos);
  EXPECT_EQ(source.find("/* OM2_"), std::string_view::npos);
  EXPECT_NE(source.find("#include \"runtime/om2_dyn_runtime_internal.h\""), std::string_view::npos);
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, ExecConstGeneratedSoRestoresArenaAndRejectsInvalidBlobs) {
  ProgramInfo program;
  ASSERT_NO_FATAL_FAILURE(program_body_fixture::BuildExecConstProgram(program));

  ProgramBodyCodegenOption option;
  option.model_name = "exec_const_probe";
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
void CheckLifecycleLogSource(const std::string &source) {
  EXPECT_NE(source.find("#if defined(__GNUC__) || defined(__clang__)"), std::string::npos);
  EXPECT_NE(source.find("#define OM2_COLD_NOINLINE __attribute__((cold, noinline))"), std::string::npos);
  EXPECT_NE(source.find("#define OM2_EXPORT __attribute__((visibility(\"default\")))"), std::string::npos);
  EXPECT_NE(source.find("#define OM2_LIKELY(cond) __builtin_expect(!!(cond), 1)"), std::string::npos);
  EXPECT_NE(source.find("#define OM2_UNLIKELY(cond) __builtin_expect(!!(cond), 0)"), std::string::npos);
}

void CheckLifecycleModelSource(const std::string &source) {
  EXPECT_EQ(source.find("kOutputInitActions"), std::string::npos);
  EXPECT_EQ(source.find("op_impl_space_registry_v2.h"), std::string::npos);
  EXPECT_EQ(source.find("[]){"), std::string::npos);
  EXPECT_EQ(source.find("if (__builtin_expect("), std::string::npos);
  EXPECT_NE(source.find("const Plan kModelPlan = Om2DynamicProgramBody::MakePlan({nullptr, 0U}, false);"),
            std::string::npos);
  for (const auto *api : {"GertModelLoad(", "GertModelRun(", "GertModelRunAsync(", "GertModelUnload("}) {
    EXPECT_EQ(source.find(api), std::string::npos);
  }
}

void CheckLifecycleArtifactLayout(const ProgramBodyCodegenResult &generated, const ProgramBodyCodegenOption &option) {
  const std::set<std::string> expected_files{"lifecycle_probe.cpp",
                                             "om2_model_api.h",
                                             "om2_model_api_utils.h",
                                             "register/kernel_registry.h",
                                             "Makefile",
                                             "runtime/om2_dyn_common.h",
                                             "runtime/om2_dyn_program_body_base.h",
                                             "runtime/om2_dyn_runtime_api.h",
                                             "runtime/om2_dyn_runtime_internal.h",
                                             "runtime/om2_dyn_runtime_detail.h",
                                             "runtime/om2_dyn_runtime_init.h",
                                             "runtime/om2_dyn_runtime.cc",
                                             "runtime/om2_dyn_bindings.cc",
                                             "runtime/om2_dyn_constants.cc",
                                             "runtime/om2_dyn_kernel_context.cc"};
  std::set<std::string> actual_files;
  for (const auto &artifact : generated.artifacts) {
    ASSERT_NE(artifact.file_name, nullptr);
    EXPECT_TRUE(actual_files.emplace(artifact.file_name.get()).second);
    const std::string name = GertGetStr(artifact.file_name);
    const std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    if (name == "runtime/om2_dyn_common.h") {
      CheckLifecycleLogSource(source);
    }
    if (name == option.source_file_name) {
      CheckLifecycleModelSource(source);
    }
    if (name == "runtime/om2_dyn_runtime.cc") {
      for (const auto *api : {"GertModelLoad(", "GertModelRun(", "GertModelRunAsync(", "GertModelUnload("}) {
        EXPECT_NE(source.find(api), std::string::npos);
      }
      EXPECT_NE(source.find("RuntimeImpl::RunAsync("), std::string::npos);
    }
  }
  EXPECT_EQ(actual_files, expected_files);
}

void RunLifecycleWithGuardedLegacyPrefix(ge::om2_test::GeneratedModelRunner &runner, GertModelRunConfig run) {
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
}

void CheckLifecycleEventsAfterUnload(const std::array<uintptr_t, 10U> &events, const void *allocator_a,
                                     const void *allocator_b) {
  EXPECT_EQ(events[0], 1U);
  EXPECT_EQ(events[1], 4U);
  EXPECT_EQ(events[2], 1U);
  EXPECT_EQ(events[4], reinterpret_cast<uintptr_t>(allocator_a));
  EXPECT_EQ(events[5], 0U);
  EXPECT_EQ(events[6], reinterpret_cast<uintptr_t>(allocator_b));
  EXPECT_EQ(events[7], 0U);
  EXPECT_EQ(events[8], 0U);  // Run cleanup must not restore the Load binding.
  EXPECT_EQ(events[9], 4U);  // Init resource survives every Run and is consumed by DeInit.
}

TEST_F(ProgramBodyCodegenUT, GeneratedSoPreservesLifecycleAndRebindsEachRunAllocator) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "lifecycle_probe";
  option.source_file_name = "lifecycle_probe.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(LifecycleProgram(), option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(CheckLifecycleArtifactLayout(generated, option));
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
  ASSERT_NO_FATAL_FAILURE(RunLifecycleWithGuardedLegacyPrefix(runner, run));
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  CheckLifecycleEventsAfterUnload(events, &allocator_a, &allocator_b);
}
uint32_t RecordLoadOutputCreator(const ge::FastNode *, KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  ++events[0U];
  auto *resource = new uintptr_t *(events);
  context->GetOutput(0U)->Set(resource, [](void *pointer) {
    auto *owned = static_cast<uintptr_t **>(pointer);
    ++(*owned)[4U];
    delete owned;
  });
  return events[6U] == 0U ? ge::GRAPH_SUCCESS : ge::GRAPH_FAILED;
}

uint32_t RecordUnexpectedLoadKernelRun(KernelContext *context) {
  ++context->GetInputValue<uintptr_t *>(0U)[5U];
  return ge::GRAPH_SUCCESS;
}

uint32_t CheckLoadOutputOrder(const ge::FastNode *, KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  const auto *batch = context->GetInputPointer<gert::ContinuousVector>(1U);
  if (events[0U] != 1U || batch == nullptr || batch->GetSize() != 0U || context->GetInputValue<void *>(2U) != nullptr ||
      context->GetInputValue<void *>(3U) != nullptr) {
    return ge::GRAPH_FAILED;
  }
  ++events[1U];
  return ge::GRAPH_SUCCESS;
}
uint32_t FailAfterLoadOutputs(const ge::FastNode *, KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events[1U] != 1U || context->GetInputPointer<gert::GertTensorData>(1U) == nullptr ||
      context->GetInputPointer<gert::GertTensorData>(2U) == nullptr || context->GetInputValue<void *>(3U) != nullptr) {
    return ge::GRAPH_PARAM_INVALID;
  }
  ++events[2U];
  return ge::GRAPH_FAILED;
}
uint32_t ObserveUnexpectedOutputCreator(const ge::FastNode *, KernelContext *context) {
  ++context->GetInputValue<uintptr_t *>(0U)[3U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2MixedOutputCheckInit).RunFunc(RecordUnexpectedLoadKernelRun).OutputsCreator(CheckLoadOutputOrder);
REGISTER_KERNEL(Om2MixedOutputFail).RunFunc(RecordUnexpectedLoadKernelRun).OutputsCreator(FailAfterLoadOutputs);
REGISTER_KERNEL(Om2MixedOutputLater)
    .RunFunc(RecordUnexpectedLoadKernelRun)
    .OutputsCreator(ObserveUnexpectedOutputCreator);

REGISTER_KERNEL(Om2MixedOutputInitProbe).RunFunc(RecordUnexpectedLoadKernelRun).OutputsCreator(RecordLoadOutputCreator);

TEST_F(ProgramBodyCodegenUT, LoadOutputActionsPreserveOrderAndRollBackOnFirstError) {
  auto program = program_body_fixture::MixedOutputInitProgram();
  ProgramBodyCodegenOption option;
  option.model_name = "mixed_output_init";
  option.source_file_name = "mixed_output_init.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);

  const auto path = std::filesystem::path(OM2_GENERATED_FIXTURE_DIR) / option.model_name / "mixed_output_init.so";
  const auto close_library = [](void *library) { (void)dlclose(library); };
  const std::unique_ptr<void, decltype(close_library)> library(dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL),
                                                               close_library);
  ASSERT_NE(library.get(), nullptr) << dlerror();
  const auto load_model = reinterpret_cast<decltype(&GertModelLoad)>(dlsym(library.get(), "GertModelLoad"));
  ASSERT_NE(load_model, nullptr);
  for (const bool fail_registered_creator : {false, true}) {
    SCOPED_TRACE(fail_registered_creator);
    std::array<uintptr_t, 7U> events{};
    events[6U] = fail_registered_creator;
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = events.data();
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    GertModelHandle handle = &events;  // The C entry point must clear the caller's slot on failure.
    testing::internal::CaptureStderr();
    const auto ret = load_model(&load, &handle, nullptr);
    const auto diagnostics = testing::internal::GetCapturedStderr();
    if (fail_registered_creator) {
      EXPECT_EQ(ret, ACL_ERROR_FAILURE);
      EXPECT_NE(diagnostics.find("LoadOutputInit init[0] (registered_output) failed"), std::string::npos);
      EXPECT_EQ(events, (std::array<uintptr_t, 7U>{1U, 0U, 0U, 0U, 1U, 0U, 1U}));
    } else {
      EXPECT_EQ(ret, ACL_ERROR_FAILURE);
      EXPECT_NE(diagnostics.find("LoadOutputInit main[1] (fail_output) failed"), std::string::npos);
      EXPECT_EQ(events, (std::array<uintptr_t, 7U>{1U, 1U, 1U, 0U, 1U, 0U, 0U}));
    }
    EXPECT_EQ(handle, nullptr);
  }
}

std::vector<std::pair<size_t, size_t>> UnsignedTableTokens(const std::string &source, const char *table) {
  std::vector<std::pair<size_t, size_t>> tokens;
  const auto name = source.find(table);
  if (name == std::string::npos) {
    return tokens;
  }
  const auto start = source.find('{', name);
  const auto end = source.find("};", start);
  if (start == std::string::npos || end == std::string::npos) {
    return tokens;
  }
  static const std::regex pattern(R"re(//[^\n]*|/\*[\s\S]*?\*/|"(?:\\.|[^"\\])*"|\b[0-9]+U\b)re");
  for (auto it = std::sregex_iterator(source.begin() + start, source.begin() + end, pattern);
       it != std::sregex_iterator(); ++it) {
    if (*(*it)[0U].first >= '0' && *(*it)[0U].first <= '9') {
      tokens.emplace_back(start + it->position(), it->length());
    }
  }
  return tokens;
}

void ReplaceGeneratedTableValue(std::string &source, const char *table_name, const char *old_value,
                                const char *new_value) {
  const auto table = source.find(table_name);
  ASSERT_NE(table, std::string::npos);
  auto value = source.find(old_value, table);
  if (std::string(table_name) == "const uint32_t kPortChainIds[]") {
    const auto tokens = UnsignedTableTokens(source, table_name);
    ASSERT_FALSE(tokens.empty());
    value = tokens.front().first;
  }
  ASSERT_LT(value, source.find("};", table));
  ASSERT_EQ(source.substr(value, std::strlen(old_value)), old_value);
  source.replace(value, std::strlen(old_value), new_value);
}

void CheckEightColumns(const std::string &source, const char *table, const std::vector<uint32_t> &expected) {
  const auto tokens = UnsignedTableTokens(source, table);
  ASSERT_EQ(tokens.size(), expected.size());
  for (size_t i = 0U; i < tokens.size(); ++i) {
    EXPECT_EQ(std::stoul(source.substr(tokens[i].first, tokens[i].second - 1U)), expected[i]);
    if (i != 0U && expected.size() > 8U) {
      const auto line = source.rfind('\n', tokens[i].first);
      const auto previous = source.rfind('\n', tokens[i - 1U].first);
      EXPECT_EQ(line != previous, i % 8U == 0U);
    }
  }
}

TEST_F(ProgramBodyCodegenUT, ExecCallOperandsWrapPerCallAndEscapeZeroOperandNames) {
  for (const size_t count : {0U, 1U, 8U, 9U, 17U}) {
    codegen_detail::DynamicProgramModel model;
    model.chains.resize(count);
    model.graph_chain_count = count;
    codegen_detail::DynamicKernelCodegenInfo kernel{};
    kernel.kernel_type = "Probe";
    kernel.execution_node_name = "call\r\n\\";
    kernel.impl_type = KernelImplType::kCodegenImpl;
    kernel.description.helper = "Probe";
    for (uint32_t i = 0U; i < count; ++i) {
      kernel.description.chains.push_back(i);
    }
    model.main.push_back(kernel);
    codegen_detail::BuildSharedExecPlan(model);
    ASSERT_TRUE(model.codegen_valid);
    ASSERT_EQ(model.exec_calls.size(), 1U);
    const auto source = codegen_detail::EmitBoundExecSupport(model);
    ASSERT_NO_FATAL_FAILURE(CheckEightColumns(source, "kExecCallChainIds{{", kernel.description.chains));
    EXPECT_NE(source.find("// call\\r\\n\\\\ -> Exec_Probe."), std::string::npos);
    EXPECT_NE(source.find("std::array<ExecCallDef, 1U>"), std::string::npos);
    EXPECT_EQ(source.find("// site"), std::string::npos);
  }
}

TEST_F(ProgramBodyCodegenUT, RuntimeBindingIndicesKeepShortTablesAndWrapLongTables) {
  for (const size_t count : {0U, 1U, 8U, 9U, 17U}) {
    codegen_detail::RuntimeBindingSources bindings;
    for (uint32_t i = 0U; i < count; ++i) {
      bindings.stream_chains.push_back(i);
    }
    codegen_detail::PlanArrays arrays;
    EXPECT_FALSE(codegen_detail::EmitRuntimeBindingInitializer(bindings, arrays).empty());
    if (count == 0U) {
      EXPECT_TRUE(arrays.Source().empty());
    } else {
      ASSERT_NO_FATAL_FAILURE(CheckEightColumns(arrays.Source(), "kPlanArray0[]", bindings.stream_chains));
    }
  }
}

codegen_detail::DynamicProgramModel RegisteredBranchRows(size_t count) {
  codegen_detail::DynamicProgramModel model;
  model.graph_chain_count = 1U;
  model.main_plan_type = ProgramPlanType::kStructuredTopological;
  model.main_root_region_index = 0U;
  model.main_regions.resize(2U);
  ProgramStep branch;
  branch.kind = ProgramStepKind::kIf;
  branch.if_info.selector_chain_index = 0U;
  branch.if_info.selector_value_type = Om2ValueType::kUInt32T;
  branch.if_info.branches = {{0U, 1U}};
  model.main_regions[0U].steps.push_back(branch);
  for (size_t i = 0U; i < count * 2U; ++i) {
    codegen_detail::DynamicKernelCodegenInfo kernel{};
    kernel.impl_type = i % 2U == 0U ? KernelImplType::kEmptyImpl : KernelImplType::kRunFuncImpl;
    model.main.push_back(kernel);
    ProgramStep step;
    step.kernel_index = static_cast<uint32_t>(i);
    model.main_regions[1U].steps.push_back(step);
  }
  return model;
}

TEST_F(ProgramBodyCodegenUT, BranchScheduleColumnsFollowFilteredStepCount) {
  for (const size_t count : {0U, 1U, 8U, 9U, 17U}) {
    auto model = RegisteredBranchRows(count);
    codegen_detail::DirectMainRuns runs;
    std::string calls;
    ASSERT_TRUE(codegen_detail::EmitMainProgramCalls(model, runs, calls));
    EXPECT_NE(calls.find("case 0U:"), std::string::npos);
    if (count == 0U) {
      EXPECT_TRUE(runs.tables.str().empty());
      continue;
    }
    ASSERT_EQ(runs.names.size(), 1U);
    std::vector<uint32_t> expected;
    for (uint32_t i = 0U; i < count; ++i) {
      expected.push_back(2U * i + 1U);
    }
    const auto table = runs.tables.str();
    ASSERT_NO_FATAL_FAILURE(CheckEightColumns(table, (runs.names[0U] + "[]").c_str(), expected));
    ASSERT_NO_FATAL_FAILURE(
        CheckEightColumns(table, (runs.names[0U] + "Ops[]").c_str(), std::vector<uint32_t>(count, 0U)));
  }
}

TEST_F(ProgramBodyCodegenUT, KernelDefinitionsNameEveryLegalImplementationAndOutputPolicy) {
  codegen_detail::DynamicProgramModel model;
  model.graph_chain_count = 1U;
  model.main.resize(1U);
  model.main[0U].inputs = {0U};
  const std::array<const char *, 3U> impls{{"kEmptyImpl", "kRunFuncImpl", "kCodegenImpl"}};
  const std::array<const char *, 5U> outputs{
      {"kGraphBound", "kOutputsCreator", "kRuntimeAllocated", "kTemporary", "kCodegenOutput"}};
  for (size_t impl = 0U; impl < impls.size(); ++impl) {
    for (size_t output = 0U; output < outputs.size(); ++output) {
      model.main[0U].impl_type = static_cast<KernelImplType>(impl);
      model.main[0U].output_policy = static_cast<OutputCreatePolicy>(output);
      for (const auto index : {0U, kInvalidProgramIndex}) {
        model.main[0U].compute_node_index = index;
        std::ostringstream source;
        EXPECT_FALSE(codegen_detail::EmitProgramInitializer(model, source).empty());
        const auto row = std::string(index == 0U ? "0U, " : "kNoComputeNode, ") + impls[impl] + ", " + outputs[output];
        EXPECT_NE(source.str().find(row), std::string::npos);
      }
    }
  }
}

TEST_F(ProgramBodyCodegenUT, KernelDefinitionTablesRejectOutOfRangeCodes) {
  for (const bool invalid_impl : {false, true}) {
    codegen_detail::DynamicProgramModel model;
    model.main.resize(1U);
    model.main[0U].impl_type = invalid_impl ? static_cast<KernelImplType>(UINT8_MAX) : KernelImplType::kRunFuncImpl;
    model.main[0U].output_policy =
        invalid_impl ? OutputCreatePolicy::kGraphBound : static_cast<OutputCreatePolicy>(UINT8_MAX);
    std::ostringstream source;
    EXPECT_TRUE(codegen_detail::EmitProgramInitializer(model, source).empty());
    EXPECT_TRUE(source.str().empty());
  }
}

TEST_F(ProgramBodyCodegenUT, RejectsInvalidKernelCodesBeforePublishingAnyArtifact) {
  GertRuntimeStub runtime;
  for (const bool invalid_impl : {false, true}) {
    auto program = program_body_fixture::RegistryBindingProgram(false);
    auto &kernel = program.main.kernels[0U];
    kernel.impl_type = invalid_impl ? static_cast<KernelImplType>(UINT8_MAX) : KernelImplType::kRunFuncImpl;
    kernel.output_policy = invalid_impl ? OutputCreatePolicy::kGraphBound : static_cast<OutputCreatePolicy>(UINT8_MAX);
    ProgramBodyCodegenOption option;
    option.model_name = "invalid_kernel_code";
    option.source_file_name = "invalid_kernel_code.cpp";
    option.makefile_file_name = "Makefile";
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    runtime.GetSlogStub().Clear();
    EXPECT_NE(ProgramBodyCodegen().Generate(program, option, result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
    const auto logs = runtime.GetSlogStub().GetLogs(DLOG_ERROR);
    EXPECT_TRUE(std::any_of(logs.begin(), logs.end(), [](const auto &log) {
      return log.content.find("implementation, or output policy") != std::string::npos;
    }));
  }
}

TEST_F(ProgramBodyCodegenUT, RejectsInvalidPortTableBeforeCreatingAnyOutput) {
  // slow_test_limit = 15000
  // Compiles three malformed model SOs to verify Load rejects each before creating outputs.
  ProgramBodyCodegenOption option;
  option.model_name = "invalid_ports";
  option.source_file_name = "invalid_ports.cpp";
  option.makefile_file_name = "Makefile";
  struct Mutation {
    const char *table;
    const char *old_value;
    const char *new_value;
  };
  const Mutation mutations[] = {
      {"const uint32_t kPortChainIds[]", "0U", "4294967295U"},
      {"const KernelDef kInitKernels[]", "{0U, 1U}", "{static_cast<size_t>(-1), 1U}"},
      {"const KernelDef kInitKernels[]", "{0U, 1U}", "{1U, static_cast<size_t>(-1)}"},
  };
  for (const auto &mutation : mutations) {
    SCOPED_TRACE(mutation.new_value);
    ProgramBodyCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program_body_fixture::MixedOutputInitProgram(), option, generated),
              ge::SUCCESS);
    const auto file = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [&](const auto &artifact) {
      return option.source_file_name == GertGetStr(artifact.file_name);
    });
    ASSERT_NE(file, generated.artifacts.end());
    std::string source(reinterpret_cast<const char *>(file->data.get()), file->data_size);
    ASSERT_NO_FATAL_FAILURE(ReplaceGeneratedTableValue(source, mutation.table, mutation.old_value, mutation.new_value));
    file->data = GertMakeFileData(source.data(), source.size());
    file->data_size = source.size();

    GertModelDataFile so;
    ASSERT_EQ(ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so,
                                                    false),
              ge::SUCCESS);
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    std::array<uintptr_t, 7U> events{};
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = events.data();
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    EXPECT_EQ(runner.Load(load), ACL_ERROR_FAILURE);
    EXPECT_EQ(events, (std::array<uintptr_t, 7U>{}));
  }
}

ProgramInfo BoundResolveProgram() {
  auto program = RegistryBindingProgram(false);
  program.main.kernels.clear();
  program.main.regions[0U].steps.clear();
  program.chains.push_back({2U, ChainSourceKind::kKernelOutput});
  program.chains.push_back({3U, ChainSourceKind::kKernelPrivate});
  KernelProgramInfo resolve;
  resolve.kernel_type = "ResolveKernelFuncHandle";
  resolve.execution_node_name = "bound_resolve";
  resolve.impl_type = KernelImplType::kCodegenImpl;
  resolve.inputs = {{0U, Om2ValueType::kVoidPtr}};
  resolve.outputs = {{2U, Om2ValueType::kVoidPtr}};
  resolve.code_builder = CreateCacheableResolveFuncHandleCodeBuilder(3U, 0U, 0U, 0U, 0U, 2U, false);
  program.main.kernels.push_back(std::move(resolve));
  ProgramStep step;
  step.kernel_index = 0U;
  program.main.regions[0U].steps.push_back(step);
  return program;
}

TEST_F(ProgramBodyCodegenUT, ValidatesPrivateChainSuffixMetadataBeforePublishingArtifacts) {
  const auto program = BoundResolveProgram();
  ProgramBodyCodegenOption option;
  option.model_name = "private_chain_validation";
  option.source_file_name = "private_chain_validation.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  const auto model = OutputArtifactText(generated, option.source_file_name);
  EXPECT_NE(model.find("std::array<ResolveCache, 1U> resolve_caches_{};"), std::string::npos);
  EXPECT_NE(model.find("chains_[3U + i].Set(&resolve_caches_[i], nullptr)"), std::string::npos);
  const std::vector<ChainInfo> invalid{
      {UINT32_MAX, ChainSourceKind::kKernelPrivate},
      {4U, ChainSourceKind::kKernelPrivate},
      {3U, ChainSourceKind::kKernelPrivate, ChainBindingPhase::kLoad},
      {3U, ChainSourceKind::kKernelPrivate, ChainBindingPhase::kNone, ChainBindingKind::kRtSession},
      {3U, ChainSourceKind::kKernelPrivate, ChainBindingPhase::kNone, ChainBindingKind::kNone, 0}};
  for (const auto &chain : invalid) {
    auto bad = program;
    bad.chains.back() = chain;
    generated.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(bad, option, generated), ge::SUCCESS);
    EXPECT_TRUE(generated.artifacts.empty());
  }
}

TEST_F(ProgramBodyCodegenUT, RejectsPrivateGraphPortsAndOutOfRangeCacheReferences) {
  for (size_t mode = 0U; mode < 4U; ++mode) {
    auto program = BoundResolveProgram();
    auto &kernel = program.main.kernels[0U];
    if (mode == 0U) {
      kernel.inputs[0U].chain_index = 3U;
    } else if (mode == 1U) {
      kernel.outputs[0U].chain_index = 3U;
    } else {
      kernel.code_builder =
          CreateCacheableResolveFuncHandleCodeBuilder(mode == 2U ? 4U : UINT32_MAX, 0U, 0U, 0U, 0U, 2U, false);
    }
    ProgramBodyCodegenOption option;
    option.model_name = "private_graph_port";
    option.source_file_name = "private_graph_port.cpp";
    option.makefile_file_name = "Makefile";
    ProgramBodyCodegenResult generated;
    generated.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    EXPECT_TRUE(generated.artifacts.empty());
  }
}

void CheckCorruptBoundLoad(const ProgramInfo &program, const ProgramBodyCodegenOption &option,
                           const GertModelLoadConfig &load, const std::array<const char *, 3U> &mutation) {
  SCOPED_TRACE(mutation[0U]);
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  const auto file = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [&](const auto &artifact) {
    return option.source_file_name == GertGetStr(artifact.file_name);
  });
  ASSERT_NE(file, generated.artifacts.end());
  std::string source(reinterpret_cast<const char *>(file->data.get()), file->data_size);
  const auto table = source.find(mutation[0U]);
  ASSERT_NE(table, std::string::npos);
  auto value = source.find(mutation[1U], table);
  size_t length = std::strlen(mutation[1U]);
  if (std::string(mutation[0U]) == "kExecCallChainIds{{") {
    const auto tokens = UnsignedTableTokens(source, mutation[0U]);
    const auto index = std::string(mutation[1U]) == "3U" ? 2U : 0U;
    ASSERT_LT(index, tokens.size());
    value = tokens[index].first;
    length = tokens[index].second;
    ASSERT_EQ(source.substr(value, length), mutation[1U]);
  }
  ASSERT_LT(value, source.find("};", table));
  source.replace(value, length, mutation[2U]);
  file->data = GertMakeFileData(source.data(), source.size());
  file->data_size = source.size();
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  testing::internal::CaptureStderr();
  const auto status = runner.Load(load);
  const auto error = testing::internal::GetCapturedStderr();
  EXPECT_EQ(status, ACL_ERROR_FAILURE);
  EXPECT_NE(error.find("candidate->InitExecCalls() failed"), std::string::npos) << error;
}

TEST_F(ProgramBodyCodegenUT, RejectsCorruptBoundIdsOffsetsAndTotalAtLoad) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig",
        "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
        "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  auto program = BoundResolveProgram();
  ProgramBodyCodegenOption option;
  option.model_name = "invalid_binding";
  option.source_file_name = "invalid_binding.cpp";
  option.makefile_file_name = "Makefile";
  const std::array<std::array<const char *, 3U>, 6U> mutations{{{{"kExecCallChainIds{{", "0U", "4U"}},
                                                                {{"kExecCallChainIds{{", "0U", "4294967295U"}},
                                                                {{"kExecCalls{{", "{0U, 3U,", "{0U, 2U,"}},
                                                                {{"kExecCallChainIds{{", "3U", "4U"}},
                                                                {{"kExecCalls{{", "{0U,", "{static_cast<size_t>(-1),"}},
                                                                {{"kBoundArgCount = ", "5U", "1U"}}}};
  std::array<uintptr_t, 2U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  {
    ProgramBodyCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    GertModelDataFile so;
    ASSERT_EQ(ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so,
                                                    false),
              ge::SUCCESS);
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  }
  for (const auto &mutation : mutations) {
    ASSERT_NO_FATAL_FAILURE(CheckCorruptBoundLoad(program, option, load, mutation));
  }
}

class InvalidOutputSpec final : public KernelCodeBuilder {
 public:
  explicit InvalidOutputSpec(OutputInitSpec spec) : spec_(spec) {}
  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }
  OutputInitSpec GetOutputInitSpec() const override {
    return spec_;
  }

 private:
  OutputInitSpec spec_;
};

TEST_F(ProgramBodyCodegenUT, RejectsInvalidLoadOutputActionWithoutPublishingArtifacts) {
  auto program = program_body_fixture::MixedOutputInitProgram();
  ProgramBodyCodegenOption option;
  option.model_name = "invalid_output_init";
  option.source_file_name = "invalid_output_init.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  const auto valid = CreateEmptyBatchHbmOutputCodeBuilder(3U)->GetOutputInitSpec();
  const std::array<OutputInitSpec, 2U> invalid{{{}, {valid.initializer, program.chains.size(), 0U}}};
  for (const auto &spec : invalid) {
    program.init.kernels[2U].code_builder = std::make_shared<InvalidOutputSpec>(spec);
    generated.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    EXPECT_TRUE(generated.artifacts.empty());
  }
  auto &kernel = program.init.kernels[2U];
  kernel.impl_type = KernelImplType::kRunFuncImpl;
  kernel.code_builder = KernelCodeBuilderFactory::GetInstance().Create("GatherShapesKernel");
  ASSERT_NE(kernel.code_builder, nullptr);
  generated.artifacts.resize(1U);
  EXPECT_NE(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  EXPECT_TRUE(generated.artifacts.empty());
}

TEST_F(ProgramBodyCodegenUT, RejectsOutputInitializerSymbolsThatAreNotInternalIdentifiers) {
  auto program = program_body_fixture::MixedOutputInitProgram();
  ProgramBodyCodegenOption option;
  option.model_name = "invalid_output_symbol";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  for (const auto *symbol : {"", "builtin::InitOutput", "InitOutput<T>", "0bad", "InitOutput();", "line\nname"}) {
    SCOPED_TRACE(symbol);
    const OutputInitializerDesc initializer{symbol, {}};
    program.init.kernels[2U].code_builder = std::make_shared<InvalidOutputSpec>(OutputInitSpec{&initializer, 3U, 0U});
    ProgramBodyCodegenResult generated;
    generated.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    EXPECT_TRUE(generated.artifacts.empty());
  }
  constexpr KernelSourceRequirement missing_asset[] = {RequireRuntimeAsset("runtime/kernel/missing_output.h")};
  const std::array<OutputInitializerDesc, 2U> invalid_requirements{{
      {"InitEmptyBatchHbmOutput", {nullptr, 1U}},
      {"InitEmptyBatchHbmOutput", Require(missing_asset)},
  }};
  for (const auto &initializer : invalid_requirements) {
    program.init.kernels[2U].code_builder = std::make_shared<InvalidOutputSpec>(OutputInitSpec{&initializer, 3U, 0U});
    ProgramBodyCodegenResult generated;
    generated.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    EXPECT_TRUE(generated.artifacts.empty());
  }
}

void CheckGeneratedPortOrder(const ProgramInfo &program, const std::string &source) {
  const auto tokens = UnsignedTableTokens(source, "const uint32_t kPortChainIds[]");
  ASSERT_FALSE(tokens.empty());
  std::vector<uint32_t> actual;
  for (const auto &token : tokens) {
    actual.push_back(static_cast<uint32_t>(std::stoul(source.substr(token.first, token.second - 1U))));
  }
  std::vector<uint32_t> expected;
  for (const auto *block : {&program.init, &program.main, &program.deinit}) {
    for (const auto &kernel : block->kernels) {
      for (const auto *ports : {&kernel.inputs, &kernel.outputs}) {
        for (const auto &port : *ports) {
          expected.push_back(port.chain_index);
        }
      }
    }
  }
  EXPECT_EQ(actual, expected);
}

TEST_F(ProgramBodyCodegenUT, InternsOutputInitializersOnceAndRetainsEmptyAndSparseActions) {
  auto program = program_body_fixture::MixedOutputInitProgram();
  program.chains.push_back({7U, ChainSourceKind::kKernelOutput});
  auto repeated = program.init.kernels[1U];
  repeated.execution_node_name = "second_empty_batch";
  repeated.code_builder = CreateEmptyBatchHbmOutputCodeBuilder(7U);
  program.init.kernels.insert(program.init.kernels.begin() + 3U, repeated);
  ProgramBodyCodegenOption option;
  option.model_name = "shared_output_initializers";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  const auto table = OutputArtifactText(generated, "runtime/om2_dyn_runtime_init.h");
  const std::string initializer = "&builtin::InitEmptyBatchHbmOutput";
  const auto first = table.find(initializer);
  ASSERT_NE(first, std::string::npos);
  EXPECT_EQ(table.find(initializer, first + initializer.size()), std::string::npos);
  const auto identity = table.find("&builtin::InitLightweightIdentityOutput");
  const auto copy = table.find("&builtin::InitCopyFlowTensorOutput");
  ASSERT_NE(identity, std::string::npos);
  ASSERT_NE(copy, std::string::npos);
  EXPECT_LT(first, identity);
  EXPECT_LT(identity, copy);
  const auto source = OutputArtifactText(generated, option.source_file_name);
  EXPECT_NE(source.find("{1U, false, false, 1U, 3U, 0U}"), std::string::npos);
  EXPECT_NE(source.find("{2U, false, true, 2U, 0U, 0U}"), std::string::npos);
  EXPECT_NE(source.find("{1U, false, false, 3U, 7U, 0U}"), std::string::npos);
  EXPECT_NE(source.find("{3U, true, true, 0U, 0U, 0U}"), std::string::npos);
  ASSERT_NO_FATAL_FAILURE(CheckGeneratedPortOrder(program, source));
}

void CheckCorruptOutputActionLoad(const std::array<const char *, 2U> &mutation) {
  SCOPED_TRACE(mutation[1U]);
  ProgramBodyCodegenOption option;
  option.model_name = "corrupt_output_action";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program_body_fixture::MixedOutputInitProgram(), option, generated),
            ge::SUCCESS);
  auto source = OutputArtifactText(generated, option.source_file_name);
  const auto value = source.find(mutation[0U]);
  ASSERT_NE(value, std::string::npos);
  source.replace(value, std::strlen(mutation[0U]), mutation[1U]);
  for (auto &artifact : generated.artifacts) {
    if (option.source_file_name == GertGetStr(artifact.file_name)) {
      artifact.data = GertMakeFileData(source.data(), source.size());
      artifact.data_size = source.size();
    }
  }
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<uintptr_t, 7U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  testing::internal::CaptureStderr();
  const auto status = runner.Load(load);
  const auto error = testing::internal::GetCapturedStderr();
  EXPECT_EQ(status, ACL_ERROR_FAILURE);
  EXPECT_NE(error.find("LoadOutputInit init[1] (empty_batch) failed"), std::string::npos) << error;
  EXPECT_EQ(events, (std::array<uintptr_t, 7U>{1U, 0U, 0U, 0U, 1U, 0U, 0U}));
}

TEST_F(ProgramBodyCodegenUT, RejectsCorruptOutputInitializerSlotsAndChainsAndRollsBack) {
  // slow_test_limit = 15000
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  const std::array<std::array<const char *, 2U>, 3U> mutations{{
      {{"{1U, false, false, 1U, 3U, 0U}", "{999U, false, false, 1U, 3U, 0U}"}},
      {{"{1U, false, false, 1U, 3U, 0U}", "{0U, false, false, 1U, 3U, 0U}"}},
      {{"{1U, false, false, 1U, 3U, 0U}", "{1U, false, false, 1U, 999U, 0U}"}},
  }};
  for (const auto &mutation : mutations) {
    ASSERT_NO_FATAL_FAILURE(CheckCorruptOutputActionLoad(mutation));
  }
}

TEST_F(ProgramBodyCodegenUT, GeneratedLoadFailureReleasesPartialInitResourceExactlyOnce) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  auto program = LifecycleProgram();
  program.init.kernels[0].kernel_type = "Om2TestPartialInitFailure";
  ProgramBodyCodegenOption option;
  option.model_name = "partial_init_failure";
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
  program.main.kernels[0].kernel_type = "Om2TestReadRegistryValue";
  ProgramBodyCodegenOption option;
  option.model_name = "registry_not_required";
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

struct CustomDeserializeCalls {
  size_t device = 0U;
  size_t host = 0U;
};

class CustomDeserializeProbe final : public ge::PortableOp {
 public:
  CustomDeserializeProbe(size_t &calls, const ge::graphStatus result) : calls_(calls), result_(result) {}
  ge::graphStatus Serialize(std::vector<uint8_t> &) override {
    return ge::GRAPH_SUCCESS;
  }
  ge::graphStatus Deserialize(const std::vector<uint8_t> &bytes) override {
    ++calls_;
    EXPECT_EQ(bytes, (std::vector<uint8_t>{1U, 2U}));
    return result_;
  }

 private:
  size_t &calls_;
  ge::graphStatus result_;
};

class CustomRestoreRegistration {
 public:
  explicit CustomRestoreRegistration(const char *name) : name_(name) {}
  ~CustomRestoreRegistration() {
    ge::CustomOpFactory::RemoveCustomOps({name_});
  }
  void Register(const ge::OpBackend backend, const ge::BaseOpCreator &creator,
                const ge::OpRegistrationPriority priority = ge::OpRegistrationPriority::kTop) {
    ASSERT_EQ(ge::CustomOpFactory::RegisterCustomOpCreator(name_, backend, priority, ge::OpEngine::kCustom, creator),
              ge::GRAPH_SUCCESS);
  }

 private:
  ge::AscendString name_;
};

void ExpectCustomBinaryLoad(const std::vector<std::string> &names, const std::vector<std::vector<uint8_t>> &bytes,
                            const aclError expected, const bool null_data = false) {
  ProgramBodyCodegenOption option;
  option.model_name = "lifecycle_probe";
  option.source_file_name = "lifecycle_probe.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(LifecycleProgram(), option, generated), ge::SUCCESS);
  const auto init = OutputArtifactText(generated, "runtime/om2_dyn_runtime_init.h");
  EXPECT_NE(init.find("OpBackend backend) __attribute__((weak))"), std::string::npos);
  EXPECT_NE(init.find("static_cast<BackendFactory>(&ge::CustomOpFactory::CreateOrGetCustomOp)"), std::string::npos);
  EXPECT_NE(init.find("if (op == nullptr && backend_factory != nullptr)"), std::string::npos);
  EXPECT_NE(init.find("ge::OpBackend::kHostCPU"), std::string::npos);
  gert::GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);
  std::vector<const char *> files;
  std::vector<const void *> data;
  std::vector<uint64_t> sizes;
  for (size_t i = 0U; i < names.size(); ++i) {
    files.push_back(names[i].c_str());
    data.push_back(null_data ? nullptr : bytes[i].data());
    sizes.push_back(bytes[i].size());
  }
  std::array<uintptr_t, 10U> events{};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  load.bin_files = files.data();
  load.bin_data = data.data();
  load.bin_size = sizes.data();
  load.bin_num = files.size();
  EXPECT_EQ(runner.Load(load), expected);
  EXPECT_EQ(events[0], expected == ACL_SUCCESS ? 1U : 0U);
  if (expected == ACL_SUCCESS) {
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

TEST_F(ProgramBodyCodegenUT, CustomKernelRestoresDeviceAndHostWithDevicePriority) {
  CustomDeserializeCalls device_only, host_only, both;
  CustomRestoreRegistration device_registration("Om2RestoreDeviceOnly");
  CustomRestoreRegistration host_registration("Om2RestoreHostOnly");
  CustomRestoreRegistration both_registration("Om2RestoreBoth");
  ASSERT_NO_FATAL_FAILURE(device_registration.Register(ge::OpBackend::kDevice, [&device_only]() {
    return std::make_unique<CustomDeserializeProbe>(device_only.device, ge::GRAPH_SUCCESS);
  }));
  ASSERT_NO_FATAL_FAILURE(host_registration.Register(ge::OpBackend::kHostCPU, [&host_only]() {
    return std::make_unique<CustomDeserializeProbe>(host_only.host, ge::GRAPH_SUCCESS);
  }));
  ASSERT_NO_FATAL_FAILURE(both_registration.Register(ge::OpBackend::kDevice, [&both]() {
    return std::make_unique<CustomDeserializeProbe>(both.device, ge::GRAPH_SUCCESS);
  }));
  ASSERT_NO_FATAL_FAILURE(both_registration.Register(ge::OpBackend::kHostCPU, [&both]() {
    return std::make_unique<CustomDeserializeProbe>(both.host, ge::GRAPH_SUCCESS);
  }));
  ASSERT_NO_FATAL_FAILURE(
      ExpectCustomBinaryLoad({"Om2RestoreDeviceOnly_123_CustomKernel.bin", "Om2RestoreHostOnly_123_CustomKernel.bin",
                              "Om2RestoreBoth_123_CustomKernel.bin"},
                             {{1U, 2U}, {1U, 2U}, {1U, 2U}}, ACL_SUCCESS));
  EXPECT_EQ(device_only.device, 1U);
  EXPECT_EQ(device_only.host, 0U);
  EXPECT_EQ(host_only.device, 0U);
  EXPECT_EQ(host_only.host, 1U);
  EXPECT_EQ(both.device, 1U);
  EXPECT_EQ(both.host, 0U);
}

TEST_F(ProgramBodyCodegenUT, CustomKernelFailureDoesNotRetryAnotherBackend) {
  for (const bool portable : {false, true}) {
    SCOPED_TRACE(portable);
    CustomDeserializeCalls calls;
    CustomRestoreRegistration registration("Om2RestoreFailure");
    ASSERT_NO_FATAL_FAILURE(registration.Register(ge::OpBackend::kDevice, [&calls, portable]() {
      if (portable) {
        return std::unique_ptr<ge::BaseCustomOp>(new CustomDeserializeProbe(calls.device, ge::GRAPH_FAILED));
      }
      return std::unique_ptr<ge::BaseCustomOp>(new ge::BaseCustomOp());
    }));
    ASSERT_NO_FATAL_FAILURE(registration.Register(ge::OpBackend::kHostCPU, [&calls]() {
      return std::make_unique<CustomDeserializeProbe>(calls.host, ge::GRAPH_SUCCESS);
    }));
    ASSERT_NO_FATAL_FAILURE(
        ExpectCustomBinaryLoad({"Om2RestoreFailure_123_CustomKernel.bin"}, {{1U, 2U}}, ACL_ERROR_FAILURE));
    EXPECT_EQ(calls.device, portable ? 1U : 0U);
    EXPECT_EQ(calls.host, 0U);
  }
}

TEST_F(ProgramBodyCodegenUT, CustomKernelMissingOrBottomOnlyRegistrationRejectsLoad) {
  CustomDeserializeCalls calls;
  CustomRestoreRegistration registration("Om2RestoreBottom");
  ASSERT_NO_FATAL_FAILURE(registration.Register(
      ge::OpBackend::kHostCPU,
      [&calls]() { return std::make_unique<CustomDeserializeProbe>(calls.host, ge::GRAPH_SUCCESS); },
      ge::OpRegistrationPriority::kBottom));
  ASSERT_NO_FATAL_FAILURE(
      ExpectCustomBinaryLoad({"Om2RestoreUnregistered_123_CustomKernel.bin"}, {{1U, 2U}}, ACL_ERROR_FAILURE));
  ASSERT_NO_FATAL_FAILURE(
      ExpectCustomBinaryLoad({"Om2RestoreBottom_123_CustomKernel.bin"}, {{1U, 2U}}, ACL_ERROR_FAILURE));
  EXPECT_EQ(calls.host, 0U);
}

TEST_F(ProgramBodyCodegenUT, CustomKernelRejectsInvalidAndConflictingBinariesBeforeDeserialization) {
  CustomDeserializeCalls calls;
  CustomRestoreRegistration registration("Om2RestoreBinary");
  ASSERT_NO_FATAL_FAILURE(registration.Register(ge::OpBackend::kHostCPU, [&calls]() {
    return std::make_unique<CustomDeserializeProbe>(calls.host, ge::GRAPH_SUCCESS);
  }));
  const std::string name = "Om2RestoreBinary_123_CustomKernel.bin";
  ASSERT_NO_FATAL_FAILURE(ExpectCustomBinaryLoad({name}, {{1U, 2U}}, ACL_ERROR_FAILURE, true));
  ASSERT_NO_FATAL_FAILURE(ExpectCustomBinaryLoad({name}, {{}}, ACL_ERROR_FAILURE));
  ASSERT_NO_FATAL_FAILURE(ExpectCustomBinaryLoad({name, name}, {{1U, 2U}, {3U, 4U}}, ACL_ERROR_FAILURE));
  EXPECT_EQ(calls.host, 0U);
  ASSERT_NO_FATAL_FAILURE(ExpectCustomBinaryLoad({name, name}, {{1U, 2U}, {1U, 2U}}, ACL_SUCCESS));
  EXPECT_EQ(calls.host, 1U);
}

TEST_F(ProgramBodyCodegenUT, CustomKernelMissingWeakBackendFactoryStillLoadsTheSo) {
  const auto root = std::filesystem::path(OM2_GENERATED_FIXTURE_DIR);
  EXPECT_EQ(ReadGeneratedFixture(root / "legacy_custom_deserializer.cpp"),
            program_body_fixture::LegacyCustomDeserializerSource());
  void *const handle = dlopen((root / "legacy_custom_deserializer.so").c_str(), RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr) << dlerror();
  struct CloseLibrary {
    void *handle;
    ~CloseLibrary() {
      (void)dlclose(handle);
    }
  } close{handle};
  using Probe = int (*)();
  const auto backend_available = reinterpret_cast<Probe>(dlsym(handle, "Om2LegacyBackendAvailable"));
  const auto deserialize = reinterpret_cast<Probe>(dlsym(handle, "Om2LegacyDeserialize"));
  ASSERT_NE(backend_available, nullptr);
  ASSERT_NE(deserialize, nullptr);
  EXPECT_EQ(backend_available(), 0);
  EXPECT_EQ(deserialize(), ACL_ERROR_FAILURE);
}

}  // namespace
}  // namespace om2
}  // namespace gert
