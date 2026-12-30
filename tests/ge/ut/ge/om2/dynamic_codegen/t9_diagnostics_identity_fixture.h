/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_OM2_TEST_T9_DIAGNOSTICS_IDENTITY_FIXTURE_H_
#define GE_OM2_TEST_T9_DIAGNOSTICS_IDENTITY_FIXTURE_H_

void SaveT9CompiledInputs(const ProgramVariantsCodegenResult &generated, const ProgramBodyCodegenOption &option,
                          const GertModelDataFile &so) {
  const auto *raw = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
  if (raw == nullptr || *raw == '\0') {
    return;
  }
  const auto root = std::filesystem::path(raw) / option.model_name / "compiled-input";
  std::filesystem::create_directories(root);
  std::ofstream manifest(root / "files.tsv");
  for (const auto &file : generated.artifacts) {
    const auto path = root / GertGetStr(file.file_name);
    std::filesystem::create_directories(path.parent_path());
    std::ofstream output(path, std::ios::binary);
    ASSERT_TRUE(output.is_open());
    if (file.data_size != 0U) {
      output.write(reinterpret_cast<const char *>(file.data.get()), file.data_size);
    }
    manifest << GertGetStr(file.file_name) << '\t' << file.data_size << '\n';
  }
  std::ofstream constants(root / "exec_const.bin", std::ios::binary);
  if (!generated.exec_const_blob.empty()) {
    constants.write(reinterpret_cast<const char *>(generated.exec_const_blob.data()), generated.exec_const_blob.size());
  }
  std::ofstream binary(root / "actual.so", std::ios::binary);
  binary.write(reinterpret_cast<const char *>(so.data.get()), so.data_size);
}
void CompileT9Observed(ProgramVariants &variants, const ProgramBodyCodegenOption &option,
                       ProgramVariantsCodegenResult &generated, GertModelDataFile &so, bool fused = false) {
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  if (fused) {
    ASSERT_NO_FATAL_FAILURE(AddT9FusedHelper(generated, option));
  }
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  ASSERT_NO_FATAL_FAILURE(InstrumentT9Diagnostics(generated, option));
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ASSERT_NO_FATAL_FAILURE(SaveT9CompiledInputs(generated, option, so));
}

void T9CheckFusedEvents(const T9Symbols &diagnostics, const T9FusedHost &host, uint64_t failure) {
  const auto events = diagnostics.Events();
  const auto count = [&](const std::string &kind, uint32_t member) {
    return std::count_if(events.begin(), events.end(), [&](const auto &event) {
      return event.text.find("[KernelTrace][" + kind + "]") != std::string::npos &&
             event.text.find("[t9_member_" + std::to_string(member) + "]") != std::string::npos;
    });
  };
  size_t cursor = 0U;
  for (uint32_t i = 0U; i < 3U; ++i) {
    const bool executed = failure == UINT64_MAX || i <= failure;
    const bool succeeded = failure == UINT64_MAX || i < failure;
    EXPECT_EQ(host.calls[i], executed ? 1U : 0U);
    EXPECT_EQ(count("Begin", i), executed ? 1 : 0);
    EXPECT_EQ(count("End", i), succeeded ? 1 : 0);
    if (!executed) {
      continue;
    }
    ASSERT_LT(cursor + 1U, events.size());
    EXPECT_NE(events[cursor++].text.find("[KernelTrace][Begin]"), std::string::npos);
    EXPECT_EQ(events[cursor++].text, "BUSINESS " + std::to_string(i));
    if (succeeded) {
      ASSERT_LT(cursor, events.size());
      EXPECT_NE(events[cursor++].text.find("[KernelTrace][End]"), std::string::npos);
    }
  }
  EXPECT_EQ(cursor, events.size());
  for (const auto &event : events) {
    if (event.level == DLOG_DEBUG) {
      EXPECT_NE(event.text.find(failure == UINT64_MAX ? "round=2" : "round=1"), std::string::npos);
    }
  }
}

TEST_F(ProgramBodyCodegenUT, T9FusedTraceMarksOnlyActuallyExecutedMembersAndSuccessfulEnds) {
  GertRuntimeStub runtime;
  runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "1");
  auto variants = T9FusedVariants();
  auto option = DualOption("t9_fused_failure");
  ProgramVariantsCodegenResult generated;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileT9Observed(variants, option, generated, so, true));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadSymbols api(runner);
  T9Symbols diagnostics(runner);
  ASSERT_TRUE(diagnostics.Valid());
  T9FusedHost host;
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &host;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  GertModelHandle handle = nullptr;
  ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
  for (uint64_t failure : {uint64_t{1U}, UINT64_MAX}) {
    diagnostics.reset();
    std::fill(std::begin(host.calls), std::end(host.calls), 0U);
    host.fail = failure;
    GertModelRunConfig run;
    EXPECT_EQ(api.run(handle, &run, nullptr), failure == UINT64_MAX ? ACL_SUCCESS : ACL_ERROR_FAILURE);
    ASSERT_NO_FATAL_FAILURE(T9CheckFusedEvents(diagnostics, host, failure));
    EXPECT_EQ(diagnostics.count(kT9InfoQuery), 0U);
    EXPECT_EQ(diagnostics.count(kT9DebugQuery), 0U);
  }
  EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
}

void T9ExpectTaskLine(const std::vector<T9Symbols::Event> &events, size_t lane, const PlannedExecutionUnit &unit,
                      const std::string &branch, size_t launch) {
  const auto prefix = "worker=" + std::to_string(lane) + "(";
  const auto task = ") task " + std::to_string(unit.progress) + ": ";
  const auto found = std::find_if(events.begin(), events.end(), [&](const auto &event) {
    return event.text.find("[LoadTask]") != std::string::npos && event.text.find(prefix) != std::string::npos &&
           event.text.find(task) != std::string::npos &&
           (branch.empty() ? event.text.find(" branch(") == std::string::npos
                           : event.text.find(branch) != std::string::npos);
  });
  ASSERT_NE(found, events.end()) << prefix << task << branch;
  EXPECT_EQ(found->level, DLOG_DEBUG);
  const auto identity = unit.kind == ExecutionUnitKind::kKernel ? "[id=" + std::to_string(unit.kernel_index) + ","
                        : unit.kind == ExecutionUnitKind::kStructuredIsland
                            ? "Island [root_step=" + std::to_string(unit.root_step_index) + "]"
                            : "BranchDispatch [dispatch=" + std::to_string(unit.dispatch_index) + "]";
  EXPECT_NE(found->text.find(identity), std::string::npos);
  std::string waits;
  for (const auto &wait : unit.waits) {
    waits += (waits.empty() ? "" : ", ") + std::string("worker") + std::to_string(wait.worker_index) + " task " +
             std::to_string(wait.progress);
  }
  if (waits.empty()) {
    EXPECT_EQ(found->text.find(" wait=["), std::string::npos);
  } else {
    EXPECT_NE(found->text.find(" wait=[" + waits + "]"), std::string::npos);
  }
  if (unit.required_launch_progress == 0U) {
    EXPECT_EQ(found->text.find(" wait_launch="), std::string::npos);
  } else {
    EXPECT_NE(found->text.find(" wait_launch=[worker" + std::to_string(launch) + " task " +
                               std::to_string(unit.required_launch_progress) + "]"),
              std::string::npos);
  }
}
void T9CheckTaskProgress(const T9Symbols &diagnostics, const ProgramBlock &program, size_t n) {
  std::vector<ExecTaskType> roles;
  for (const auto &kernel : program.kernels) {
    roles.push_back(
        ClassifyKernelTask((kernel.is_custom_kernel ? kernel.execution_node_name : kernel.kernel_type).c_str(), n));
  }
  MultiThreadProgramPlan reference;
  ASSERT_TRUE(BuildMultiThreadProgramPlan(program, roles, n, reference));
  const auto events = diagnostics.Events();
  size_t expected = 0U;
  for (size_t lane = 0U; lane < n; ++lane) {
    for (const auto &unit : reference.workers[lane].units) {
      ++expected;
      ASSERT_NO_FATAL_FAILURE(T9ExpectTaskLine(events, lane, unit, "", reference.launch_worker_index));
    }
  }
  for (size_t d = 0U; d < reference.branch_dispatches.size(); ++d) {
    for (const auto &branch : reference.branch_dispatches[d].branches) {
      const auto label =
          " branch(dispatch=" + std::to_string(d) + ", value=" + std::to_string(branch.selector_value) + ")";
      for (size_t lane = 0U; lane < n; ++lane) {
        for (const auto &unit : branch.workers[lane].units) {
          ++expected;
          ASSERT_NO_FATAL_FAILURE(T9ExpectTaskLine(events, lane, unit, label, reference.launch_worker_index));
        }
      }
    }
  }
  EXPECT_EQ(std::count_if(events.begin(), events.end(),
                          [](const auto &event) { return event.text.find("[LoadTask]") != std::string::npos; }),
            static_cast<int64_t>(expected));
}

std::map<uint32_t, uint32_t> T9CheckTaskAssignments(const T9Symbols &diagnostics, size_t n) {
  std::map<uint32_t, uint32_t> owners;
  std::set<uint32_t> lanes;
  const std::regex line("worker=([0-9]+)\\(([A-Z]+)\\) task ([0-9]+):");
  const std::regex kernel("id=([0-9]+),");
  for (const auto &event : diagnostics.Events()) {
    EXPECT_EQ(event.text.find("[LoadWorker]"), std::string::npos);
    std::smatch match;
    if (event.text.find("[LoadTask]") == std::string::npos || !std::regex_search(event.text, match, line)) {
      continue;
    }
    const auto lane = static_cast<uint32_t>(std::stoul(match[1U]));
    EXPECT_LT(lane, n);
    lanes.insert(lane);
    EXPECT_EQ(match[2U].str(), lane == 0U ? "MEMORY" : (lane == 1U && n > 2U ? "LAUNCH" : "NORMAL"));
    EXPECT_GT(std::stoul(match[3U]), 0U);
    const auto &tasks = event.text;
    for (auto i = std::sregex_iterator(tasks.begin(), tasks.end(), kernel); i != std::sregex_iterator(); ++i) {
      owners[std::stoul((*i)[1U])] = lane;
    }
  }
  EXPECT_FALSE(lanes.empty());
  return owners;
}
void T9RunWithoutResampling(LoadSymbols &api, T9Symbols &diagnostics, GertRuntimeStub &runtime, GertModelHandle handle,
                            const std::map<uint32_t, uint32_t> &owners, bool debug) {
  diagnostics.reset();
  runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
  GertModelRunConfig run;
  EXPECT_EQ(api.run(handle, &run, nullptr), ACL_SUCCESS);
  EXPECT_EQ(diagnostics.count(kT9InfoQuery), 0U);
  EXPECT_EQ(diagnostics.count(kT9DebugQuery), 0U);
  EXPECT_EQ(diagnostics.count(kT9Tid), debug ? 6U : 0U);
  EXPECT_EQ(diagnostics.count(kT9DebugRecord), debug ? 6U : 0U);
  EXPECT_EQ(diagnostics.count(kT9PoolRun), 1U);
  std::map<uint32_t, uint64_t> lane_tids;
  size_t business = 0U;
  for (const auto &event : diagnostics.Events()) {
    if (event.level != -1) {
      continue;
    }
    ++business;
    const auto member = static_cast<uint32_t>(std::stoul(event.text.substr(std::strlen("BUSINESS "))));
    const auto owner = owners.find(member);
    ASSERT_NE(owner, owners.end());
    lane_tids.emplace(owner->second, event.tid);
    EXPECT_EQ(lane_tids.at(owner->second), event.tid);
    EXPECT_NE(event.tid, static_cast<uint64_t>(::syscall(SYS_gettid)));
    std::ifstream comm("/proc/self/task/" + std::to_string(event.tid) + "/comm");
    std::string name;
    ASSERT_TRUE(comm.is_open());
    std::getline(comm, name);
    EXPECT_EQ(name, "ge_exe_tasktd");
  }
  EXPECT_EQ(business, owners.size());
  std::set<uint64_t> tids;
  for (const auto &lane : lane_tids) {
    EXPECT_TRUE(tids.insert(lane.second).second);
  }
}

void T9CheckLoadLevel(const T9Symbols &diagnostics, const ProgramBlock &program, size_t n, bool debug,
                      std::map<uint32_t, uint32_t> &owners) {
  if (debug) {
    owners = T9CheckTaskAssignments(diagnostics, n);
    ASSERT_NO_FATAL_FAILURE(T9CheckTaskProgress(diagnostics, program, n));
  } else {
    EXPECT_EQ(diagnostics.count(kT9Format), 0U);
    const auto events = diagnostics.Events();
    EXPECT_EQ(std::count_if(events.begin(), events.end(),
                            [](const auto &e) { return e.text.find("[LoadPlan]") != std::string::npos; }),
              1);
    EXPECT_FALSE(std::any_of(events.begin(), events.end(),
                             [](const auto &e) { return e.text.find("[LoadTask]") != std::string::npos; }));
    owners = n == 2U   ? std::map<uint32_t, uint32_t>{{0U, 1U}, {1U, 1U}, {2U, 1U}}
             : n == 3U ? std::map<uint32_t, uint32_t>{{0U, 2U}, {1U, 2U}, {2U, 2U}}
                       : std::map<uint32_t, uint32_t>{{0U, 2U}, {1U, 3U}, {2U, 4U}};
  }
}

TEST_F(ProgramBodyCodegenUT, T9InfoHasOnlySummaryAndDebugListsTasksWithoutWorkerRuns) {
  GertRuntimeStub runtime;
  auto variants = T9FusedVariants();
  auto option = DualOption("t9_worker_identities");
  ProgramVariantsCodegenResult generated;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileT9Observed(variants, option, generated, so, true));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadSymbols api(runner);
  T9Symbols diagnostics(runner);
  ASSERT_TRUE(diagnostics.Valid());
  std::array<char, 16U> before{};
  ASSERT_EQ(pthread_getname_np(pthread_self(), before.data(), before.size()), 0);
  for (const size_t n : {2U, 3U, 10U}) {
    const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", std::to_string(n).c_str());
    for (bool debug : {false, true}) {
      runtime.GetSlogStub().SetLevel(debug ? DLOG_DEBUG : DLOG_INFO);
      diagnostics.reset();
      T9FusedHost host;
      GertModelDynamicLoadConfig dynamic;
      dynamic.rt_session = &host;
      GertModelLoadConfig load;
      load.dynamic_config = &dynamic;
      GertModelHandle handle = nullptr;
      ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
      EXPECT_EQ(diagnostics.meta(handle, 0U), debug ? 1U : 0U);
      EXPECT_EQ(diagnostics.count(kT9PoolRun), 0U);
      std::map<uint32_t, uint32_t> owners;
      ASSERT_NO_FATAL_FAILURE(T9CheckLoadLevel(diagnostics, variants.multithread->main, n, debug, owners));
      EXPECT_EQ(owners.size(), 3U);
      std::array<char, 16U> after{};
      ASSERT_EQ(pthread_getname_np(pthread_self(), after.data(), after.size()), 0);
      EXPECT_STREQ(after.data(), before.data());
      ASSERT_NO_FATAL_FAILURE(T9RunWithoutResampling(api, diagnostics, runtime, handle, owners, debug));
      diagnostics.reset();
      EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
      EXPECT_EQ(diagnostics.count(kT9InfoQuery), 0U);
      EXPECT_EQ(diagnostics.count(kT9DebugQuery), 0U);
      ASSERT_EQ(pthread_getname_np(pthread_self(), after.data(), after.size()), 0);
      EXPECT_STREQ(after.data(), before.data());
    }
  }
}

TEST_F(ProgramBodyCodegenUT, T9WaitOnlyLoadHasTasksWithoutDiagnosticWorkerRuns) {
  GertRuntimeStub runtime;
  runtime.GetSlogStub().SetLevel(DLOG_INFO);
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", "3");
  auto variants = LoadSelectionVariants();
  ASSERT_NO_FATAL_FAILURE(SetLoadMemoryMain(variants, true));
  const auto option = DualOption("t9_wait_only_identity");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ReplacePoolImport(generated, "GeOm2RunStaticWorkerPool", false);
  ASSERT_NO_FATAL_FAILURE(InstrumentLoadRuntime(generated, option));
  ASSERT_NO_FATAL_FAILURE(InstrumentT9Diagnostics(generated, option));
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ASSERT_NO_FATAL_FAILURE(SaveT9CompiledInputs(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadSymbols api(runner);
  T9Symbols diagnostics(runner);
  ASSERT_TRUE(diagnostics.Valid());
  LoadHost host;
  GertModelDynamicLoadConfig dynamic;
  GertModelLoadConfig load;
  BindLoadHost(host, generated, dynamic, load);
  diagnostics.reset();
  GertModelHandle handle = nullptr;
  ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
  EXPECT_EQ(api.workers(handle), 3U);
  EXPECT_EQ(diagnostics.count(kT9PoolRun), 0U);
  EXPECT_EQ(diagnostics.count(kT9Format), 0U);
  EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
}

struct T9RollbackHost {
  uint64_t events[8]{};
  uint64_t count{0U};
  uint64_t live{0U};
};
template <size_t I>
uint32_t T9ResourceInit(KernelContext *context) {
  auto *host = context->GetInputValue<T9RollbackHost *>(0U);
  host->events[host->count++] = 10U + I;
  ++host->live;
  context->GetOutput(0U)->Set(new uint64_t(I), nullptr);
  return ge::GRAPH_SUCCESS;
}
template <size_t I>
uint32_t T9ResourceDeinit(KernelContext *context) {
  auto *host = context->GetInputValue<T9RollbackHost *>(0U);
  auto *resource = context->GetOutput(0U)->GetValue<uint64_t *>();
  if (resource == nullptr || *resource != I) {
    return ge::GRAPH_FAILED;
  }
  host->events[host->count++] = 20U + I;
  --host->live;
  delete resource;
  context->GetOutput(0U)->Set(nullptr, nullptr);
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2T9Init0).RunFunc(T9ResourceInit<0U>);
REGISTER_KERNEL(Om2T9Init1).RunFunc(T9ResourceInit<1U>);
REGISTER_KERNEL(Om2T9Deinit0).RunFunc(T9ResourceDeinit<0U>);
REGISTER_KERNEL(Om2T9Deinit1).RunFunc(T9ResourceDeinit<1U>);
ProgramVariants T9RollbackVariants() {
  auto variants = T9FusedVariants();
  for (auto *p : {&variants.serial, variants.multithread.get()}) {
    p->chains.push_back({2U, ChainSourceKind::kKernelOutput});
    p->chains.push_back({3U, ChainSourceKind::kKernelOutput});
    for (auto *block : {&p->init, &p->deinit}) {
      block->kernels.clear();
      block->regions.resize(1U);
      block->regions[0U].steps.clear();
      for (size_t j = 0U; j < 2U; ++j) {
        const size_t i = block == &p->init ? j : 1U - j;
        KernelProgramInfo kernel;
        kernel.execution_node_name = "resource_" + std::to_string(i);
        const std::string type = std::string(block == &p->init ? "Om2T9Init" : "Om2T9Deinit") + std::to_string(i);
        program_body_fixture::UseRegisteredKernel(kernel, type.c_str(), {{0U, Om2ValueType::kVoidPtr}},
                                                  {{static_cast<uint32_t>(i + 2U), Om2ValueType::kVoidPtr}});
        block->kernels.push_back(std::move(kernel));
        ProgramStep step;
        step.kernel_index = j;
        block->regions[0U].steps.push_back(step);
      }
    }
  }
  return variants;
}
void T9CheckInfoLifecycle(LoadSymbols &api, T9Symbols &diagnostics, GertRuntimeStub &runtime) {
  for (const bool info : {true, false, true}) {
    runtime.GetSlogStub().SetLevel(info ? DLOG_INFO : DLOG_ERROR);
    diagnostics.reset();
    T9RollbackHost host;
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = &host;
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    GertModelHandle handle = nullptr;
    const auto ret = api.Load(load, handle);
    ASSERT_EQ(ret, ACL_SUCCESS);
    EXPECT_EQ(host.live, 2U);
    EXPECT_EQ(diagnostics.count(kT9PoolRun), 0U);
    if (!info) {
      for (auto counter : {kT9Describe, kT9Format, kT9Tid, kT9InstanceId}) {
        EXPECT_EQ(diagnostics.count(counter), 0U);
      }
    } else {
      const auto events = diagnostics.Events();
      EXPECT_TRUE(std::any_of(events.begin(), events.end(),
                              [](const auto &event) { return event.text.find("[LoadPlan]") != std::string::npos; }));
    }
    EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
    EXPECT_EQ(host.live, 0U);
    EXPECT_EQ(host.count, 4U);
    EXPECT_EQ((std::array<uint64_t, 4U>{host.events[0], host.events[1], host.events[2], host.events[3]}),
              (std::array<uint64_t, 4U>{10U, 11U, 21U, 20U}));
  }
}

TEST_F(ProgramBodyCodegenUT, T9InfoDiagnosticsPreserveResourceLifecycle) {
  GertRuntimeStub runtime;
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", "3");
  auto variants = T9RollbackVariants();
  auto option = DualOption("t9_identity_rollback");
  ProgramVariantsCodegenResult generated;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileT9Observed(variants, option, generated, so, true));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  LoadSymbols api(runner);
  T9Symbols diagnostics(runner);
  ASSERT_TRUE(diagnostics.Valid());
  ASSERT_NO_FATAL_FAILURE(T9CheckInfoLifecycle(api, diagnostics, runtime));
  runtime.GetSlogStub().SetLevel(DLOG_INFO);
  T9RollbackHost host;
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &host;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  GertModelHandle handle = nullptr;
  ASSERT_EQ(api.Load(load, handle), ACL_SUCCESS);
  EXPECT_EQ(api.workers(handle), 3U);
  EXPECT_EQ(api.Unload(handle), ACL_SUCCESS);
  EXPECT_EQ(host.live, 0U);
}

TEST_F(ProgramBodyCodegenUT, T9LegacyShortLoadConfigRejectsAtGuardPageWithInfoAndDebugEnabled) {
  GertRuntimeStub runtime;
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", "1");
  const auto option = DualOption("t9_legacy_short_config");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(LifecycleProgram(), option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  ASSERT_NO_FATAL_FAILURE(SaveT9CompiledInputs(generated, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  const auto load = runner.GetSymbol<decltype(&GertModelLoad)>("GertModelLoad");
  ASSERT_NE(load, nullptr);
  const size_t page = static_cast<size_t>(sysconf(_SC_PAGESIZE));
  void *mapping = mmap(nullptr, 2U * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  ASSERT_NE(mapping, MAP_FAILED);
  ASSERT_EQ(mprotect(static_cast<char *>(mapping) + page, page, PROT_NONE), 0);
  auto *config = reinterpret_cast<GertModelLoadConfig *>(static_cast<char *>(mapping) + page - sizeof(uint64_t));
  const uint64_t short_size = sizeof(uint64_t);
  ASSERT_EQ(memcpy_s(config, sizeof(short_size), &short_size, sizeof(short_size)), EOK);
  for (const auto level : {DLOG_INFO, DLOG_DEBUG}) {
    runtime.GetSlogStub().SetLevel(level);
    GertModelHandle handle = reinterpret_cast<GertModelHandle>(1U);
    EXPECT_NE(load(config, &handle, nullptr), ACL_SUCCESS);
    EXPECT_EQ(handle, nullptr);
  }
  EXPECT_EQ(munmap(mapping, 2U * page), 0);
}

#endif
