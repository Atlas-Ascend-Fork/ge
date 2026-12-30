/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_MT_RUNTIME_FIXTURE_H_
#define GE_TESTS_OM2_PROGRAM_BODY_MT_RUNTIME_FIXTURE_H_

struct MtLoadHostData {
  std::array<uintptr_t, 10U> events{};
  uint32_t (*wait)() = &gert::TaskScheduler::WaitForCurrentLaunchSubmissions;
};

ProgramVariants MtRuntimeProbeVariants(size_t kernel_count) {
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  auto &main = variants.multithread->main;
  main.kernels.clear();
  main.regions[0U].steps.clear();
  for (size_t i = 0U; i < kernel_count; ++i) {
    KernelProgramInfo kernel;
    kernel.kernel_type = "MtRuntimePrivateProbe";
    kernel.execution_node_name = "mt_probe_" + std::to_string(i);
    kernel.impl_type = KernelImplType::kRunFuncImpl;
    kernel.output_policy = OutputCreatePolicy::kTemporary;
    main.kernels.push_back(kernel);
    ProgramStep step;
    step.kernel_index = i;
    main.regions[0U].steps.push_back(step);
  }
  return variants;
}

void RunMtRuntimeProbe(ProgramVariants &variants, const char *name, const std::string &probe) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  const auto option = DualOption(name);
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, probe));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  MtLoadHostData host;
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &host;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(host.events[0U], 1U);
  EXPECT_EQ(host.events[1U], 1U);
  EXPECT_EQ(host.events[2U], 1U);
}

constexpr char kMtReclaimProbe[] = R"(
namespace om2 {
struct MtProbeHost { uintptr_t events[10U]; uint32_t (*wait)(); };
struct MtReclaimProbe {
  uint32_t (*wait)();
  bool early_free{false};
  bool fail_launch{false};
  std::atomic<uint32_t> freed{0U}, submitted{0U}, oom{0U}, recycled{0U}, wait_failed{0U};
};
uint32_t ProbeFree(gert::KernelContext *raw) {
  auto &p = *reinterpret_cast<MtReclaimProbe *>(raw);
  if (!p.early_free && p.submitted.load(std::memory_order_acquire) == 0U) { return 11U; }
  p.freed.store(1U, std::memory_order_release);
  return 0U;
}
uint32_t ProbeLaunch(gert::KernelContext *raw) {
  auto &p = *reinterpret_cast<MtReclaimProbe *>(raw);
  if (p.early_free) {
    // Force an internal OOM wait after successful Free, before this Launch can complete.
    while (p.oom.load(std::memory_order_acquire) == 0U) { std::this_thread::yield(); }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
  if (p.fail_launch) { return 12U; }
  p.submitted.store(1U, std::memory_order_release);
  return 0U;
}
uint32_t ProbeOomReclaim(gert::KernelContext *raw) {
  auto &p = *reinterpret_cast<MtReclaimProbe *>(raw);
  p.oom.store(1U, std::memory_order_release);
  const auto status = p.wait();  // The real pool's MEMORY-only SubmissionWaitScope.
  if (status != 0U) {
    p.wait_failed.fetch_add(1U, std::memory_order_relaxed);
    return status;
  }
  if (p.submitted.load(std::memory_order_acquire) == 0U) { return 13U; }
  p.recycled.fetch_add(1U, std::memory_order_relaxed);
  return 0U;
}
int32_t CheckDualFixture(Om2DynamicProgramBody &serial) {
  const auto host_wait = serial.chains_[0U].GetValue<MtProbeHost *>()->wait;
  for (size_t n : {2U, 3U, 10U}) {
    for (bool submissions : {false, true}) {
      multithread::MultiThreadSchedule schedule;
      schedule.worker_types.assign(n, 0U);
      schedule.worker_types[0U] = 1U;
      schedule.worker_types[1U] = n == 2U ? 0U : 2U;
      schedule.launch_worker_index = 1U;
      schedule.removed_launch_free_edges = submissions ? 1U : 0U;
      schedule.worker_offsets.push_back(0U);
      if (!submissions) { schedule.rows.push_back({multithread::ScheduleOp::kWait, 1U, 1U, 0U}); }
      schedule.rows.push_back({multithread::ScheduleOp::kRunKernel, 0U, submissions ? 1U : 0U, 1U});
      schedule.rows.push_back({multithread::ScheduleOp::kRunKernel, 2U, 0U, 2U});
      schedule.worker_offsets.push_back(schedule.rows.size());
      schedule.rows.push_back({multithread::ScheduleOp::kRunKernel, 1U, 0U, 1U});
      schedule.worker_offsets.push_back(schedule.rows.size());
      for (size_t lane = 2U; lane < n; ++lane) { schedule.worker_offsets.push_back(schedule.rows.size()); }
      std::vector<gert::Chain> chains(kMtPlan.model->chains.count);
      MtReclaimProbe state;
      state.wait = host_wait;
      RunEntry entries[] = {{&ProbeFree, reinterpret_cast<gert::KernelContext *>(&state)},
                            {&ProbeLaunch, reinterpret_cast<gert::KernelContext *>(&state)},
                            {&ProbeOomReclaim, reinterpret_cast<gert::KernelContext *>(&state)}};
      const ExecView view{chains.data(), {nullptr, entries, nullptr}, {0U, 3U, 0U}, 0U, &kMtPlan, &schedule};
      Exec *raw = nullptr;
      if (kMtPlan.exec.create(serial.runtime_, view, raw) != 0) { return 1; }
      std::unique_ptr<Exec> body(raw);
      if (kMtPlan.exec.start(*body) != 0) { return 2; }
      for (bool fail : {false, true, false}) {  // A successful round after failure proves all per-round state resets.
        state.early_free = submissions;
        state.fail_launch = fail;
        state.freed.store(0U); state.submitted.store(0U); state.oom.store(0U);
        state.recycled.store(0U); state.wait_failed.store(0U);
        const auto ret = kMtPlan.exec.main(*body, serial.run_stream_);
        if (!fail && (ret != 0 || state.freed.load() != 1U || state.recycled.load() != 1U)) { return 3; }
        if (fail && (ret == 0 || state.recycled.load() != 0U)) { return 4; }
        if (fail && state.early_free && (state.freed.load() != 1U || state.wait_failed.load() != 1U)) { return 5; }
        if (fail && !state.early_free && state.freed.load() != 0U) { return 6; }
      }
      kMtPlan.exec.stop(*body);
      kMtPlan.exec.stop(*body);  // Idempotent stop.
    }
  }
  return 0;
}
}
)";

TEST_F(ProgramBodyCodegenUT, LoadMtRowsUseExactPoolSignaturesAndWaitOnlyAtInternalReclaim) {
  auto variants = MtRuntimeProbeVariants(3U);
  const std::string probe = kMtReclaimProbe;
  ASSERT_NO_FATAL_FAILURE(RunMtRuntimeProbe(variants, "load_mt_reclaim_probe", probe));
}

constexpr char kMtDispatchProbe[] = R"(
namespace om2 {
struct BranchProbe {
  gert::Chain *selector;
  uint32_t value{0U};
  bool condition_fails{false};
  std::atomic<uint32_t> before{0U}, conditions{0U}, branch{0U}, after{0U};
};
uint32_t BranchBefore(gert::KernelContext *raw) {
  reinterpret_cast<BranchProbe *>(raw)->before.fetch_add(1U); return 0U;
}
uint32_t BranchCondition(gert::KernelContext *raw) {
  auto &p = *reinterpret_cast<BranchProbe *>(raw);
  p.conditions.fetch_add(1U);
  if (p.condition_fails) { return 15U; }
  p.selector->Set(reinterpret_cast<void *>(static_cast<uintptr_t>(p.value)), nullptr);
  return 0U;
}
uint32_t BranchBody(gert::KernelContext *raw) {
  reinterpret_cast<BranchProbe *>(raw)->branch.fetch_add(1U); return 0U;
}
uint32_t BranchAfter(gert::KernelContext *raw) {
  reinterpret_cast<BranchProbe *>(raw)->after.fetch_add(1U); return 0U;
}
int32_t CheckDualFixture(Om2DynamicProgramBody &serial) {
  for (size_t n : {2U, 3U, 10U}) {
    multithread::MultiThreadSchedule s;
    s.worker_types.assign(n, 0U); s.worker_types[0U] = 1U;
    s.worker_types[1U] = n == 2U ? 0U : 2U;
    s.launch_worker_index = 1U;
    const size_t selector = n == 2U ? 1U : 2U;
    s.dispatches.push_back({1U, 1U, 3U, selector, 1U, 0U, 0U, {0U, 2U}});
    s.alternatives = {{0U, 2U}, {1U, 3U}};
    s.exit_progress.assign(n, 3U);
    s.worker_offsets.push_back(0U);
    for (size_t lane = 0U; lane < n; ++lane) {
      if (lane == 0U) { s.rows.push_back({multithread::ScheduleOp::kRunKernel, 0U, 0U, 1U}); }
      else { s.rows.push_back({multithread::ScheduleOp::kWait, 0U, 1U, 0U}); }
      s.rows.push_back({multithread::ScheduleOp::kRunBranchDispatch, 0U, 0U, 3U});
      if (lane == 0U) {
        s.rows.push_back({multithread::ScheduleOp::kWait, 1U, 3U, 0U});
        s.rows.push_back({multithread::ScheduleOp::kRunKernel, 3U, 0U, 4U});
      }
      s.worker_offsets.push_back(s.rows.size());
    }
    s.branch_offsets.push_back(s.rows.size());
    for (size_t b = 0U; b < 2U; ++b) {
      for (size_t lane = 0U; lane < n; ++lane) {
        if (b == 1U && lane == 1U) { s.rows.push_back({multithread::ScheduleOp::kRunKernel, 2U, 0U, 2U}); }
        s.branch_offsets.push_back(s.rows.size());
      }
    }
    std::vector<gert::Chain> chains(4U);
    BranchProbe state; state.selector = &chains[3U];
    RunEntry entries[] = {{&BranchBefore, reinterpret_cast<gert::KernelContext *>(&state)},
                          {&BranchCondition, reinterpret_cast<gert::KernelContext *>(&state)},
                          {&BranchBody, reinterpret_cast<gert::KernelContext *>(&state)},
                          {&BranchAfter, reinterpret_cast<gert::KernelContext *>(&state)}};
    const ExecView view{chains.data(), {nullptr, entries, nullptr}, {0U, 4U, 0U}, 0U, &kMtPlan, &s};
    Exec *raw = nullptr;
    if (kMtPlan.exec.create(serial.runtime_, view, raw) != 0) { return 1; }
    std::unique_ptr<Exec> body(raw);
    if (kMtPlan.exec.start(*body) != 0) { return 2; }
    for (uint32_t value : {0U, 1U, 99U, 0U, 1U}) {
      for (bool fail : {false, true, false}) {
        state.value = value; state.condition_fails = fail;
        state.before.store(0U); state.conditions.store(0U); state.branch.store(0U); state.after.store(0U);
        const auto ret = kMtPlan.exec.main(*body, serial.run_stream_);
        if (state.before.load() != 1U || state.conditions.load() != 1U) { return 3; }
        if (value == 99U || fail) {
          if (ret == 0 || state.branch.load() != 0U || state.after.load() != 0U) { return 4; }
        } else if (ret != 0 || state.branch.load() != (value == 1U ? 1U : 0U) || state.after.load() != 1U) { return 5; }
      }
    }
    kMtPlan.exec.stop(*body);
  }
  return 0;
}
}
)";

TEST_F(ProgramBodyCodegenUT, LoadMtDispatchPublishesEmptyLaneExitsAndAbortsInvalidSelector) {
  auto variants = MtRuntimeProbeVariants(4U);
  auto &mt = *variants.multithread;
  mt.chains.push_back({3U, ChainSourceKind::kKernelOutput});
  auto &main = mt.main;
  main.plan_type = ProgramPlanType::kStructuredTopological;
  main.regions.resize(4U);
  main.regions[0U].steps.resize(1U);
  ProgramStep condition;
  condition.kernel_index = 1U;
  main.regions[1U].steps.push_back(condition);
  ProgramStep branch;
  branch.kernel_index = 2U;
  main.regions[3U].steps.push_back(branch);
  ProgramStep select;
  select.kind = ProgramStepKind::kIf;
  select.condition_region_index = 1U;
  select.if_info.condition_region_index = 1U;
  select.if_info.selector_chain_index = 3U;
  select.if_info.selector_value_type = Om2ValueType::kUInt32T;
  select.if_info.branches = {{0U, 2U}, {1U, 3U}};
  main.regions[0U].steps.push_back(select);
  ProgramStep after;
  after.kernel_index = 3U;
  main.regions[0U].steps.push_back(after);
  const std::string probe = kMtDispatchProbe;
  ASSERT_NO_FATAL_FAILURE(RunMtRuntimeProbe(variants, "load_mt_branch_probe", probe));
}

TEST_F(ProgramBodyCodegenUT, LoadMtMissingPoolImportsRemainLoadableAndProbeRequiredSignature) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  const char *symbols[] = {"GeOm2CreateStaticWorkerPool", "GeOm2DestroyStaticWorkerPool", "GeOm2RunStaticWorkerPool",
                           "GeOm2RunStaticWorkerPoolWithSubmissionWait"};
  for (size_t missing = 0U; missing < 4U; ++missing) {
    SCOPED_TRACE(symbols[missing]);
    auto variants = MtRuntimeProbeVariants(3U);
    const auto name = "load_mt_missing_pool_" + std::to_string(missing);
    const auto option = DualOption(name.c_str());
    ProgramVariantsCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
    for (auto &artifact : generated.artifacts) {
      if (std::string(GertGetStr(artifact.file_name)) == "runtime/multithread/om2_dyn_worker_pool.h") {
        const std::string source = "#define " + std::string(symbols[missing]) + " Om2TestAbsentPoolSymbol\n" +
                                   std::string(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
        artifact.data = GertMakeFileData(source.data(), source.size());
        artifact.data_size = source.size();
        const auto *root = std::getenv("GE_OM2_DEBUG_DUMP_ROOT");
        if (root != nullptr && *root != '\0') {
          std::ofstream output(std::string(root) + "/" + name + "/memfd_worker_pool.h");
          ASSERT_TRUE(output.is_open());
          output << source;
        }
      }
    }
    const bool plain = missing == 3U;
    const bool waited = missing == 2U;
    const std::string probe =
        "\nnamespace om2 {\nint32_t CheckDualFixture(Om2DynamicProgramBody &) {\n"
        "  return WorkerPoolAdapter::Probe(false) == " +
        std::string(plain ? "true" : "false") +
        " && WorkerPoolAdapter::Probe(true) == " + std::string(waited ? "true" : "false") + " ? 0 : 1;\n}\n}\n";
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, probe));
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    MtLoadHostData host;
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = &host;
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

#endif  // GE_TESTS_OM2_PROGRAM_BODY_MT_RUNTIME_FIXTURE_H_
