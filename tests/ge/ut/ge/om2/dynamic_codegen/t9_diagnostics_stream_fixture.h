/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_OM2_TEST_T9_DIAGNOSTICS_STREAM_FIXTURE_H_
#define GE_OM2_TEST_T9_DIAGNOSTICS_STREAM_FIXTURE_H_

struct T9FallbackScenario {
  const char *workers;
  const char *multi;
  bool mt;
  const char *missing;
  uint32_t reason;
  const char *name;
};

void T9CompileFallback(const T9FallbackScenario &c, size_t scenario, GertModelDataFile &so) {
  auto variants = T9FusedVariants();
  if (!c.mt) {
    variants.multithread.reset();
  }
  const std::string odd_name = "line\ncontrol\t\\" + std::string(320U, static_cast<char>(0x80U));
  for (auto *p : {&variants.serial, variants.multithread.get()}) {
    if (p != nullptr) {
      p->main.kernels[0U].execution_node_name = odd_name;
    }
  }
  const auto option = DualOption(("t9_fallback_" + std::to_string(scenario)).c_str());
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  if (c.missing != nullptr) {
    ReplacePoolImport(generated, c.missing, false);
  }
  ASSERT_NO_FATAL_FAILURE(AddT9FusedHelper(generated, option));
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  ASSERT_NO_FATAL_FAILURE(InstrumentT9Diagnostics(generated, option));
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ASSERT_NO_FATAL_FAILURE(SaveT9CompiledInputs(generated, option, so));
}

void T9CheckFallback(LoadSymbols &api, T9Symbols &diagnostics, const T9FallbackScenario &c) {
  T9FusedHost host;
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &host;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  load.model_id = 789U;
  GertModelHandle handle = nullptr;
  ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
  EXPECT_EQ(diagnostics.meta(handle, 3U), c.reason);
  EXPECT_EQ(diagnostics.meta(handle, 4U), 0U);
  EXPECT_EQ(diagnostics.meta(handle, 6U), 789U);
  const auto instance = diagnostics.meta(handle, 2U);
  EXPECT_GT(instance, 0U);
  const auto events = diagnostics.Events();
  EXPECT_TRUE(std::any_of(events.begin(), events.end(), [&](const auto &e) {
    return e.text.find("[LoadPlan]") != std::string::npos &&
           e.text.find(std::string("fallback_reason=") + c.name) != std::string::npos;
  }));
  EXPECT_LT(events.size(), 20U);  // 320 malformed continuation bytes must make bounded forward progress.
  diagnostics.reset();
  GertModelRunConfig run;
  EXPECT_EQ(api.run(handle, &run, nullptr), ACL_SUCCESS);
  for (const auto &event : diagnostics.Events()) {
    if (event.level != DLOG_DEBUG) {
      continue;
    }
    EXPECT_EQ(event.text.find('\n'), std::string::npos);
    EXPECT_EQ(event.text.find('\t'), std::string::npos);
    EXPECT_NE(event.text.find("model_id=789 instance=" + std::to_string(instance)), std::string::npos);
    EXPECT_LT(event.text.size(), 512U);
  }
  EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, T9LoadSummaryUsesActualSelectionReasonAndEscapesBoundedKernelNames) {
  GertRuntimeStub runtime;
  runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
  const T9FallbackScenario cases[] = {{"1", "0", true, nullptr, 0U, "requested_serial"},
                                      {"3", "1", true, nullptr, 1U, "load_multi_stream"},
                                      {"3", "0", false, nullptr, 3U, "missing_mt_view"},
                                      {"3", "0", true, "GeOm2CreateStaticWorkerPool", 4U, "missing_pool_lifecycle"},
                                      {"3", "0", true, "GeOm2RunStaticWorkerPool", 6U, "missing_pool_run"}};
  for (size_t scenario = 0U; scenario < std::size(cases); ++scenario) {
    const auto &c = cases[scenario];
    const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", c.workers);
    const ge::om2_test::ScopedEnvVar multi("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", c.multi);
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(T9CompileFallback(c, scenario, so));
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    LoadSymbols api(runner);
    T9Symbols diagnostics(runner);
    ASSERT_TRUE(diagnostics.Valid());
    ASSERT_NO_FATAL_FAILURE(T9CheckFallback(api, diagnostics, c));
  }
}

void T9RecordStreamCalls(std::ostream &evidence, bool info, const char *phase, const WorkerCallRecords &calls) {
  for (const auto &worker : calls) {
    for (const auto &event : worker.second) {
      evidence << "info=" << info << " phase=" << phase << " worker=" << worker.first
               << " operation=" << static_cast<int>(event.call) << " stream=" << event.stream
               << " status=" << event.result << '\n';
    }
  }
}

void T9CheckRunStreamBindings(const WorkerCallRecords &calls, const WorkerCallRecords &first, aclrtStream previous,
                              aclrtStream stream) {
  ASSERT_EQ(calls.size(), 3U);
  EXPECT_TRUE(WorkerMainRanOn(calls, stream));
  for (const auto &worker : first) {
    const auto found = calls.find(worker.first);
    ASSERT_NE(found, calls.end());
    std::vector<std::pair<CoreCall, aclrtStream>> expected;
    if (previous != nullptr) {
      expected.emplace_back(CoreCall::kUnuse, previous);
    }
    expected.emplace_back(CoreCall::kUse, stream);
    EXPECT_EQ(WorkerBindings(found->second), expected);
  }
}

void T9ExerciseRunStreams(StreamCoreObserver &observer, ge::om2_test::GeneratedModelRunner &runner, bool info,
                          std::ostream &evidence) {
  const auto a = reinterpret_cast<aclrtStream>(0x123400U);
  const auto b = reinterpret_cast<aclrtStream>(0x567800U);
  WorkerCallRecords first;
  aclrtStream previous = nullptr;
  for (const auto stream : {a, b, a}) {
    ASSERT_NO_FATAL_FAILURE(RunOnWorkerStream(observer, runner, stream));
    const auto calls = WorkerCalls(observer);
    if (first.empty()) {
      first = calls;
    }
    ASSERT_NO_FATAL_FAILURE(T9CheckRunStreamBindings(calls, first, previous, stream));
    T9RecordStreamCalls(evidence, info, stream == b ? "B" : "A", calls);
    previous = stream;
  }
}

void T9WriteStreamEvidence(const std::string &evidence) {
  const auto *dump = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
  if (dump != nullptr && *dump != '\0') {
    const auto path = std::filesystem::path(dump) / "t9-swap-matrix.txt";
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path);
    ASSERT_TRUE(output.is_open());
    output << evidence;
    ASSERT_TRUE(output.good());
  }
}

TEST_F(ProgramBodyCodegenUT, T9InfoAvoidsWorkerRunsAndPreservesAlternatingRunStreamBindings) {
  std::ostringstream evidence;
  for (const bool info : {false, true}) {
    SCOPED_TRACE(info);
    GertRuntimeStub runtime;
    runtime.GetSlogStub().SetLevel(info ? DLOG_INFO : DLOG_ERROR);
    StreamCoreObserver observer;
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_NO_FATAL_FAILURE(LoadStreamCoreModel(3U, runner));
    const auto load_calls = WorkerCalls(observer);
    EXPECT_TRUE(load_calls.empty());
    T9RecordStreamCalls(evidence, info, "Load", load_calls);
    ASSERT_NO_FATAL_FAILURE(T9ExerciseRunStreams(observer, runner, info, evidence));
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
    RecordProperty(info ? "info_on_run_count" : "info_off_run_count", 3);
    RecordProperty(info ? "info_on_load_worker_bindings" : "info_off_load_worker_bindings",
                   static_cast<int>(load_calls.size()));
  }
  ASSERT_NO_FATAL_FAILURE(T9WriteStreamEvidence(evidence.str()));
}

#endif
