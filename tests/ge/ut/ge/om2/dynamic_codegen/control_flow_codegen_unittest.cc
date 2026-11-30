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
#include <chrono>
#include <cstddef>
#include <cstring>
#include <future>
#include <thread>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "common/helper/om2/om2_utils.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "exe_graph/lowering/buffer_pool.h"
#include "exe_graph/runtime/context_extend.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "exe_graph/runtime/kernel_context.h"
#include "register/kernel_registry.h"
#include "graph/fast_graph/execute_graph.h"
#include "common/om2/dynamic_codegen/prepare/model_desc_builder.h"
#include "stub/gert_runtime_stub.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "kernel/memory/l2_mem_pool.h"
#include "../../graph/load/om2_package_test_utils.h"
#include "../../../../common/om2_generated_model_runner.h"

#include "control_flow_codegen_fixture.h"
#include "generated_so_fixture.h"
#include "common/om2/dynamic_codegen/info_collect/const_value_collector.h"
#include "common/om2/dynamic_codegen/info_collect/chain_normalizer.h"

namespace gert {
namespace om2 {
namespace {
using control_flow_fixture::BranchProgram;

using ControlFlowCodegenUT = ge::om2_test::DynamicPackageTest;

void GenerateAndRunBranches(const bool nested) {
  ProgramBodyCodegenOption option;
  option.model_name = nested ? "nested_branch_probe" : "branch_probe";
  option.interface_file_name = option.model_name + ".h";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(BranchProgram(nested), option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(LoadGeneratedSoFixture(generated.artifacts, option.model_name, so), ge::SUCCESS);
  std::array<uint64_t, 8U> events{};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic_config;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic_config;
  dynamic_config.rt_session = events.data();
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(events[5], 1U);
  std::array<uint64_t, 3U> expected_counts{};
  GertModelRunConfig run;
  const std::vector<std::array<uint64_t, 2U>> selections =
      nested ? std::vector<std::array<uint64_t, 2U>>{{0U, 1U}, {1U, 0U}, {1U, 1U}, {0U, 0U}}
             : std::vector<std::array<uint64_t, 2U>>{{0U, 0U}, {1U, 0U}, {0U, 1U}, {1U, 1U}};
  for (const auto &selection : selections) {
    events[0] = selection[0];
    events[1] = selection[1];
    const auto selected = nested && selection[0] == 1U ? 1U + selection[1] : selection[0];
    ++expected_counts[selected];
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    for (size_t branch = 0U; branch < expected_counts.size(); ++branch) {
      EXPECT_EQ(events[2U + branch], expected_counts[branch]);
    }
    EXPECT_EQ(events[7], 10U + selected);
    EXPECT_EQ(events[5], 1U);
    EXPECT_EQ(events[6], 0U);
  }
  events[0] = 2U;  // The generated switch rejects undeclared selectors without choosing a branch.
  EXPECT_NE(runner.Run(run), ACL_SUCCESS);
  for (size_t branch = 0U; branch < expected_counts.size(); ++branch) {
    EXPECT_EQ(events[2U + branch], expected_counts[branch]);
  }
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(events[5], 1U);
  EXPECT_EQ(events[6], 1U);
}

// F-01: both selectors and branch effects are observed through real generated code.
TEST_F(ControlFlowCodegenUT, GeneratedBranchExecutesOnlySelectedRegionAcrossRuns) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  GenerateAndRunBranches(false);
}

TEST_F(ControlFlowCodegenUT, GeneratedNestedBranchesPreserveInitValueAcrossRuns) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  GenerateAndRunBranches(true);
}

enum class ProbeAction : uint32_t {
  kCondition,
  kLaunch,
  kFree,
  kAllocate,
  kBeforeLaunch,
  kAfterAllocation,
  kRootReady,
  kBranchReady,
  kGuardedFree,
  kWaitForBranch,
  kAllocateWithoutRelease,
  kWaitForSelectorRelease,
  kWaitForDispatchTail,
  kSecondLaunch,
  kSecondWorkspaceFree
};

class BranchDispatchProbe final : public ge::AclRuntimeStub {
 public:
  static constexpr aclError kLaunchFailure = 456701;
  static constexpr aclError kConditionFailure = 456702;

  void Reset(bool oom, bool fail_launch, bool fail_condition) {
    events[3] = 0U;
    force_oom_ = oom;
    fail_launch_ = fail_launch;
    fail_condition_ = fail_condition;
    release_launch = false;
    allocation_succeeded = false;
    synchronized_ = false;
    allocation_failed = false;
    free_done = false;
    launch_submitted = false;
    sync_calls = 0U;
    root_ready = false;
    branch_ready = false;
    guarded_free_done = false;
    selector_started = false;
    dispatch_tail_started = false;
    release_dispatch_tail = false;
    second_launch_done = false;
    second_workspace_freed = false;
    for (auto &calls : branch_calls) {
      calls = 0U;
    }
  }

  static aclError Invoke(void *context, uint32_t branch, uint32_t operation) {
    return static_cast<BranchDispatchProbe *>(context)->Run(branch, static_cast<ProbeAction>(operation));
  }

  aclError aclrtSynchronizeStreamWithTimeout(aclrtStream stream, int32_t timeout) override {
    if (stream != AllocatorStream()) {
      return ge::AclRuntimeStub::aclrtSynchronizeStreamWithTimeout(stream, timeout);
    }
    ++sync_calls;
    if (!launch_submitted.load()) {
      return ACL_ERROR_RT_PARAM_INVALID;
    }
    synchronized_ = true;
    return ACL_SUCCESS;
  }

  static bool WaitUntil(const std::atomic<bool> &event) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (!event.load() && std::chrono::steady_clock::now() < deadline) {
      std::this_thread::yield();
    }
    return event.load();
  }

  std::array<uint64_t, 5U> events = {reinterpret_cast<uintptr_t>(&Invoke), reinterpret_cast<uintptr_t>(this)};
  std::array<std::atomic<uint32_t>, 2U> branch_calls{};
  std::atomic<uint32_t> sync_calls{0U};
  std::atomic<bool> allocation_failed{false};
  std::atomic<bool> release_launch{false};
  std::atomic<bool> free_done{false};
  std::atomic<bool> launch_submitted{false};
  std::atomic<bool> root_ready{false};
  std::atomic<bool> branch_ready{false};
  std::atomic<bool> guarded_free_done{false};
  std::atomic<bool> selector_started{false};
  std::atomic<bool> allocation_succeeded{false};
  std::atomic<bool> dispatch_tail_started{false};
  std::atomic<bool> release_dispatch_tail{false};
  std::atomic<bool> second_launch_done{false};
  std::atomic<bool> second_workspace_freed{false};

 private:
  aclrtStream AllocatorStream() {
    return &allocator_stream_;
  }

  class RecoveryAllocator final : public ge::Allocator {
   public:
    explicit RecoveryAllocator(BranchDispatchProbe &probe) : probe_(probe) {}

    ge::MemBlock *Malloc(size_t) override {
      if (probe_.force_oom_ && !probe_.synchronized_) {
        probe_.allocation_failed.store(true);
        return nullptr;
      }
      return &block_;
    }

    void Free(ge::MemBlock *) override {}

   private:
    BranchDispatchProbe &probe_;
    ge::MemBlock block_{*this, reinterpret_cast<void *>(0x1000), 1024U * 1024U};
  };

  aclError RunAllocation(ProbeAction action) {
    RecoveryAllocator l1(*this);
    memory::L2MemPool allocator(&l1, AllocatorStream());
    // ACL stub installation is local to the actual MEMORY worker.
    auto *previous = ge::AclRuntimeStub::GetInstance();
    ge::AclRuntimeStub::Install(this);
    auto *block = allocator.Malloc(1024U);
    ge::AclRuntimeStub::Install(previous);
    if (block == nullptr) {
      return ACL_ERROR_FAILURE;
    }
    block->Free();
    allocation_succeeded = true;
    if (!force_oom_ && action == ProbeAction::kAllocate) {
      release_launch = true;
    }
    return static_cast<aclError>(allocator.Finalize());
  }

  aclError Run(uint32_t branch, ProbeAction action) {
    if (action == ProbeAction::kCondition) {
      return fail_condition_ ? kConditionFailure : ACL_SUCCESS;
    }
    ++branch_calls[branch];
    switch (action) {
      case ProbeAction::kLaunch:
        if (!WaitUntil(free_done) || !WaitUntil(release_launch)) {
          return ACL_ERROR_FAILURE;
        }
        if (fail_launch_) {
          return kLaunchFailure;
        }
        launch_submitted = true;
        return ACL_SUCCESS;
      case ProbeAction::kFree:
        free_done = true;
        return ACL_SUCCESS;
      case ProbeAction::kAllocate:
      case ProbeAction::kAllocateWithoutRelease:
        return RunAllocation(action);
      default:
        return RunOther(action);
    }
  }

  aclError RunOther(ProbeAction action) {
    switch (action) {
      case ProbeAction::kBeforeLaunch:
        return ACL_SUCCESS;
      case ProbeAction::kAfterAllocation:
        return WaitUntil(allocation_succeeded) ? ACL_SUCCESS : ACL_ERROR_FAILURE;
      case ProbeAction::kRootReady:
        root_ready = true;
        return ACL_SUCCESS;
      case ProbeAction::kBranchReady:
        branch_ready = true;
        return ACL_SUCCESS;
      case ProbeAction::kGuardedFree:
        guarded_free_done = true;
        return launch_submitted.load() ? ACL_SUCCESS : ACL_ERROR_FAILURE;
      case ProbeAction::kWaitForBranch:
        return WaitUntil(branch_ready) ? ACL_SUCCESS : ACL_ERROR_FAILURE;
      case ProbeAction::kWaitForSelectorRelease:
        selector_started = true;
        return WaitUntil(release_launch) ? ACL_SUCCESS : ACL_ERROR_FAILURE;
      case ProbeAction::kWaitForDispatchTail:
        dispatch_tail_started = true;
        return WaitUntil(release_dispatch_tail) ? ACL_SUCCESS : ACL_ERROR_FAILURE;
      case ProbeAction::kSecondLaunch:
        if (!launch_submitted.load()) {
          return ACL_ERROR_FAILURE;
        }
        second_launch_done = true;
        return ACL_SUCCESS;
      case ProbeAction::kSecondWorkspaceFree:
        second_workspace_freed = true;
        return ACL_SUCCESS;
      default:
        return ACL_ERROR_FAILURE;
    }
  }

  bool force_oom_ = false;
  bool fail_launch_ = false;
  bool fail_condition_ = false;
  bool synchronized_ = false;
  int allocator_stream_ = 0;
};

std::string DispatchProbeCall(uint32_t branch, ProbeAction action, const std::string &failure = "ret") {
  return "    using Probe = aclError (*)(void *, uint32_t, uint32_t);\n"
         "    const auto probe = reinterpret_cast<Probe>(events[0]);\n"
         "    const auto ret = probe(reinterpret_cast<void *>(events[1]), " +
         std::to_string(branch) + "U, " + std::to_string(static_cast<uint32_t>(action)) +
         "U);\n"
         "    if (ret != kOk) { return " +
         failure + "; }\n";
}

ProgramInfo DispatchProgram() {
  using control_flow_fixture::AddProbe;
  using control_flow_fixture::KernelStep;
  auto program = BranchProgram(false);
  program.init = {};
  program.deinit = {};
  program.main.kernels.clear();
  AddProbe(program.main, "dispatch_condition",
           DispatchProbeCall(0U, ProbeAction::kCondition) +
               "    *chains_[1].GetPointer<uint32_t>() = static_cast<uint32_t>(events[2]);\n");
  std::vector<uint32_t> frees;
  for (uint32_t branch = 0U; branch < 2U; ++branch) {
    auto &steps = program.main.regions[2U + branch].steps;
    steps.clear();
    if (branch == 1U) {
      steps.push_back(KernelStep(static_cast<uint32_t>(program.main.kernels.size())));
      AddProbe(program.main, "dispatch_launch_prefix", DispatchProbeCall(branch, ProbeAction::kBeforeLaunch));
      program.main.kernels.back().kernel_type = "LaunchH2DCopy";
    }
    const auto launch = static_cast<uint32_t>(program.main.kernels.size());
    AddProbe(program.main, "dispatch_launch", DispatchProbeCall(branch, ProbeAction::kLaunch));
    program.main.kernels.back().kernel_type = "LaunchH2DCopy";
    AddProbe(program.main, "dispatch_free",
             DispatchProbeCall(branch, ProbeAction::kFree) +
                 "    *chains_[2].GetPointer<uint32_t>() = " + std::to_string(10U + branch) + "U;\n");
    program.main.kernels.back().kernel_type = "FreeMemHbmHoldAddr";
    AddProbe(program.main, "dispatch_allocate", DispatchProbeCall(branch, ProbeAction::kAllocate));
    program.main.kernels.back().kernel_type = "AllocMemHbm";
    steps.insert(steps.end(), {KernelStep(launch), KernelStep(launch + 1U), KernelStep(launch + 2U)});
    if (branch == 0U) {
      // Keep the Launch lane below branch 1's target until branch 0's allocation finishes.
      steps.push_back(KernelStep(static_cast<uint32_t>(program.main.kernels.size())));
      AddProbe(program.main, "dispatch_launch_tail", DispatchProbeCall(branch, ProbeAction::kAfterAllocation));
      program.main.kernels.back().kernel_type = "LaunchH2DCopy";
    }
    program.main.kernel_dependencies.insert(program.main.kernel_dependencies.end(),
                                            {{launch, launch + 1U}, {launch + 1U, launch + 2U}});
    program.main.restored_launch_free_edges.push_back({launch, launch + 1U});
    frees.push_back(launch + 1U);
  }
  AddProbe(program.main, "dispatch_continuation", "    events[3] = chains_[2].GetValue<uint32_t>();\n");
  const auto consumer = static_cast<uint32_t>(program.main.kernels.size() - 1U);
  program.main.regions[0].steps.push_back(KernelStep(consumer));
  for (const auto free : frees) {
    program.main.kernel_dependencies.push_back({free, consumer});
  }
  return program;
}

void RunDispatchCase(BranchDispatchProbe &probe, ge::om2_test::GeneratedModelRunner &runner, uint32_t selection,
                     bool oom, bool fail_launch, bool fail_condition, aclError expected) {
  SCOPED_TRACE(selection);
  probe.Reset(oom, fail_launch, fail_condition);
  probe.events[2] = selection;
  auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
  if (oom) {
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.allocation_failed));
    // The allocator must wait for this branch's Launch even though Free has completed.
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    EXPECT_EQ(probe.sync_calls.load(), 0U);
    probe.release_launch.store(true);
  }
  EXPECT_EQ(result.get(), expected);
  const bool success = expected == ACL_SUCCESS;
  for (size_t branch = 0U; branch < probe.branch_calls.size(); ++branch) {
    EXPECT_EQ(probe.branch_calls[branch].load(), (!fail_condition && selection == branch) ? 4U : 0U);
  }
  EXPECT_EQ(probe.sync_calls.load(), (oom && success) ? 1U : 0U);
  EXPECT_EQ(probe.events[3], success ? 10U + selection : 0U);
}

TEST_F(ControlFlowCodegenUT, GeneratedDispatchExecutesSelectedBranchAndRecoversFromLaunchFailure) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig",
        "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
        "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  for (size_t threads : {2U, 3U}) {
    SCOPED_TRACE(threads);
    GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
    BranchDispatchProbe probe;
    ProgramBodyCodegenOption option;
    option.model_name = "branch_dispatch_probe_" + std::to_string(threads);
    option.interface_file_name = option.model_name + ".h";
    option.source_file_name = option.model_name + ".cpp";
    option.makefile_file_name = "Makefile";
    option.thread_num = threads;
    ProgramBodyCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(DispatchProgram(), option, generated), ge::SUCCESS);
    GertModelDataFile so;
    ASSERT_EQ(ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so,
                                                    false),
              ge::SUCCESS);
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = probe.events.data();
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    RunDispatchCase(probe, runner, 0U, false, false, false, ACL_SUCCESS);
    RunDispatchCase(probe, runner, 1U, true, false, false, ACL_SUCCESS);
    RunDispatchCase(probe, runner, 0U, true, false, false, ACL_SUCCESS);
    RunDispatchCase(probe, runner, 1U, false, false, false, ACL_SUCCESS);
    RunDispatchCase(probe, runner, 1U, true, true, false, BranchDispatchProbe::kLaunchFailure);
    RunDispatchCase(probe, runner, 0U, false, false, false, ACL_SUCCESS);
    RunDispatchCase(probe, runner, 1U, false, false, false, ACL_SUCCESS);
    RunDispatchCase(probe, runner, 0U, false, false, true, BranchDispatchProbe::kConditionFailure);
    RunDispatchCase(probe, runner, 2U, false, false, false, ACL_ERROR_FAILURE);
    RunDispatchCase(probe, runner, 1U, false, false, false, ACL_SUCCESS);
    ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

class DispatchPipelineFixture {
 public:
  ProgramInfo program = BranchProgram(false);

  DispatchPipelineFixture() {
    program.init = {};
    program.deinit = {};
    program.main.kernels.clear();
    for (auto &region : program.main.regions) {
      region.steps.clear();
    }
  }

  uint32_t Add(uint32_t region, const char *name, const std::string &body, const char *type = "Om2ControlFlowProbe") {
    const auto kernel = static_cast<uint32_t>(program.main.kernels.size());
    control_flow_fixture::AddProbe(program.main, name, body);
    program.main.kernels.back().kernel_type = type;
    program.main.regions[region].steps.push_back(control_flow_fixture::KernelStep(kernel));
    return kernel;
  }

  void AddLaunchFree(uint32_t region, const std::string &launch_body, const std::string &free_body) {
    const auto launch = Add(region, "pipeline_launch", launch_body, "LaunchH2DCopy");
    const auto free = Add(region, "pipeline_free", free_body, "FreeMemHbmHoldAddr");
    program.main.restored_launch_free_edges.push_back({launch, free});
    program.main.kernel_dependencies.push_back({launch, free});
  }
};

void LoadDispatchPipeline(const ProgramInfo &program, size_t threads, ge::om2_test::GeneratedModelRunner &runner,
                          BranchDispatchProbe &probe, ProgramBodyCodegenResult &generated) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig",
        "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
        "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "dispatch_pipeline_" + std::to_string(threads);
  option.interface_file_name = option.model_name + ".h";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  option.thread_num = threads;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = probe.events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
}

TEST_F(ControlFlowCodegenUT, IndependentIfWorkOverlapsLaunchWhileRecoveryAndControlEdgesWait) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  DispatchPipelineFixture fixture;
  fixture.program.main.regions.resize(6U);
  fixture.Add(1U, "pipeline_condition", "    *chains_[1].GetPointer<uint32_t>() = 0U;\n");
  fixture.AddLaunchFree(2U, DispatchProbeCall(0U, ProbeAction::kLaunch), DispatchProbeCall(0U, ProbeAction::kFree));
  fixture.program.main.regions[0U].steps.push_back(control_flow_fixture::IfStep(1U, 1U, 2U, 3U));
  fixture.Add(0U, "independent_root", DispatchProbeCall(0U, ProbeAction::kRootReady));
  const auto selector = fixture.Add(0U, "second_selector", "    *chains_[3].GetPointer<uint32_t>() = 0U;\n");
  fixture.program.main.kernels[selector].outputs = {{3U, "selector", Om2ValueType::kUInt32T}};
  fixture.program.main.regions[0U].steps.push_back(control_flow_fixture::IfStep(3U, kInvalidProgramIndex, 4U, 5U));
  fixture.Add(4U, "independent_branch", DispatchProbeCall(1U, ProbeAction::kBranchReady));
  fixture.Add(4U, "downstream_allocation", DispatchProbeCall(1U, ProbeAction::kAllocateWithoutRelease), "AllocMemHbm");
  fixture.AddLaunchFree(4U, {}, {});
  fixture.Add(0U, "guarded_free", DispatchProbeCall(0U, ProbeAction::kGuardedFree), "FreeMemHbmHoldAddr");
  fixture.program.main.regions[0U].step_control_dependencies = {{0U, 4U}};

  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(fixture.program, 3U, runner, probe, generated));
  for (const bool oom : {false, true}) {
    SCOPED_TRACE(oom);
    probe.Reset(oom, false, false);
    auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.root_ready));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.branch_ready));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.free_done));
    // The fast path has already completed the next If's allocation, leaving only the
    // explicit control edge to prevent the root Free from running ahead of Launch.
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(oom ? probe.allocation_failed : probe.allocation_succeeded));
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    EXPECT_FALSE(probe.launch_submitted.load());
    EXPECT_FALSE(probe.guarded_free_done.load());
    EXPECT_EQ(probe.sync_calls.load(), 0U);
    probe.release_launch = true;
    EXPECT_EQ(result.get(), ACL_SUCCESS);
    EXPECT_TRUE(probe.guarded_free_done.load());
    EXPECT_EQ(probe.sync_calls.load(), oom ? 1U : 0U);
  }
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

void BuildCrossLaneSelectorProgram(DispatchPipelineFixture &fixture) {
  auto &program = fixture.program;
  auto &main = program.main;
  for (uint32_t chain = 4U; chain <= 5U; ++chain) {
    program.chains.push_back(program.chains[2U]);
    program.chains.back().index = chain;
    program.chains.back().symbol = chain + 1U;
  }
  const auto initial =
      fixture.Add(0U, "invalid_selector_initial_value", "    *chains_[1U].GetPointer<uint32_t>() = 2U;\n");
  const auto selector = fixture.Add(0U, "selector_on_lane_three",
                                    DispatchProbeCall(0U, ProbeAction::kWaitForSelectorRelease) +
                                        "    if (*chains_[1U].GetPointer<uint32_t>() != 2U) { return kFailed; }\n"
                                        "    *chains_[1U].GetPointer<uint32_t>() = 0U;\n");
  main.kernels[selector].outputs = {{1U, "selector", Om2ValueType::kUInt32T}};
  main.kernel_dependencies.push_back({initial, selector});
  fixture.Add(0U, "lane_two_prefix", {});
  const auto producer = fixture.Add(0U, "observed_producer",
                                    "    *chains_[4U].GetPointer<uint32_t>() = 7U;\n"
                                    "    *chains_[2U].GetPointer<uint32_t>() = 9U;\n");
  main.kernels[producer].outputs = {{4U, "intermediate", Om2ValueType::kUInt32T},
                                    {2U, "branch_value", Om2ValueType::kUInt32T}};
  fixture.Add(0U, "lane_two_middle", {});
  const auto consumer = fixture.Add(0U, "fusable_consumer",
                                    "    if (chains_[4U].GetValue<uint32_t>() != 7U) { return kFailed; }\n" +
                                        DispatchProbeCall(0U, ProbeAction::kWaitForBranch, "kFailed") +
                                        "    *chains_[5U].GetPointer<uint32_t>() = 8U;\n");
  main.kernels[consumer].inputs = {main.kernels[producer].outputs.front()};
  main.kernels[consumer].outputs = {{5U, "tail_value", Om2ValueType::kUInt32T}};
  fixture.Add(0U, "lane_two_tail", {});
  const auto tail =
      fixture.Add(0U, "fusable_tail", "    if (chains_[5U].GetValue<uint32_t>() != 8U) { return kFailed; }\n");
  main.kernels[tail].inputs = main.kernels[consumer].outputs;
  main.kernel_dependencies.insert(main.kernel_dependencies.end(), {{producer, consumer}, {consumer, tail}});

  main.regions[0U].steps.push_back(control_flow_fixture::IfStep(1U, kInvalidProgramIndex, 2U, 3U));
  const auto memory = fixture.Add(2U, "observes_lane_three_progress",
                                  "    if (chains_[2U].GetValue<uint32_t>() != 9U) { return kFailed; }\n" +
                                      DispatchProbeCall(0U, ProbeAction::kBranchReady),
                                  "AllocMemHbm");
  main.kernels[memory].inputs = {main.kernels[producer].outputs.back()};
  main.kernel_dependencies.push_back({producer, memory});
  fixture.AddLaunchFree(2U, {}, {});
  fixture.Add(3U, "wrong_selector", "    return kFailed;\n");
}

TEST_F(ControlFlowCodegenUT, CrossLaneSelectorAndBranchWaitPreserveObservableRootProgressDuringFusion) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  DispatchPipelineFixture fixture;
  BuildCrossLaneSelectorProgram(fixture);
  auto &program = fixture.program;
  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(program, 4U, runner, probe, generated));
  std::string generated_source;
  for (const auto &artifact : generated.artifacts) {
    generated_source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  EXPECT_NE(generated_source.find("main_fused_w3_u2"), std::string::npos);
  EXPECT_EQ(generated_source.find("main_fused_w3_u1"), std::string::npos);
  probe.Reset(false, false, false);
  auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
  EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.selector_started));
  EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
  EXPECT_FALSE(probe.branch_ready.load());
  probe.release_launch = true;
  EXPECT_EQ(result.get(), ACL_SUCCESS);
  EXPECT_TRUE(probe.branch_ready.load());
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

class ParentFreeMemBlock final : public GertMemBlock {
 public:
  void Free(int64_t) override {
    freed = true;
  }

  void *GetAddr() override {
    return this;
  }

  std::atomic<bool> freed{false};
};

uint32_t BuildParentFreeProgram(DispatchPipelineFixture &fixture) {
  auto &program = fixture.program;
  auto &main = program.main;
  const auto producer =
      fixture.Add(0U, "parent_device_allocation",
                  "    chains_[2U].Set(reinterpret_cast<void *>(events[4U]), nullptr);\n", "AllocMemHbm");
  main.kernels[producer].outputs = {{2U, "tensor_data", Om2ValueType::kGertTensorDataPtr}};
  fixture.Add(1U, "condition", "    *chains_[1U].GetPointer<uint32_t>() = 0U;\n");
  fixture.AddLaunchFree(2U, DispatchProbeCall(0U, ProbeAction::kLaunch), DispatchProbeCall(0U, ProbeAction::kFree));
  fixture.Add(2U, "launch_tail", DispatchProbeCall(0U, ProbeAction::kWaitForDispatchTail), "LaunchH2DCopy");
  main.regions[0U].steps.push_back(control_flow_fixture::IfStep(1U, 1U, 2U, 3U));
  const auto free = fixture.Add(0U, "parent_free", {}, "FreeMemory");
  auto &free_info = main.kernels[free];
  free_info.impl_type = KernelImplType::kRunFuncImpl;
  free_info.output_policy = OutputCreatePolicy::kGraphBound;
  free_info.code_builder.reset();
  free_info.inputs = main.kernels[producer].outputs;
  main.kernel_dependencies.push_back({producer, free});
  const auto allocate =
      fixture.Add(0U, "following_allocation",
                  "    auto *data = chains_[2U].GetValue<gert::GertTensorData *>();\n"
                  "    if (data == nullptr || data->GetGertMemBlock() != nullptr || data->GetAddr() == nullptr) "
                  "{ return kFailed; }\n" +
                      DispatchProbeCall(0U, ProbeAction::kAllocateWithoutRelease),
                  "AllocMemHbm");
  main.kernels[allocate].inputs = main.kernels[producer].outputs;
  fixture.Add(0U, "guarded_output", DispatchProbeCall(0U, ProbeAction::kGuardedFree), "EnsureTensorAtOutMemory");
  main.regions[0U].step_control_dependencies = {{1U, 2U}, {1U, 4U}};

  return free;
}

void RunParentFreeCases(BranchDispatchProbe &probe, ge::om2_test::GeneratedModelRunner &runner) {
  for (const auto mode : {0U, 1U, 2U, 1U}) {
    SCOPED_TRACE(mode);
    const bool oom = mode != 0U;
    const bool fail_launch = mode == 2U;
    probe.Reset(oom, fail_launch, false);
    ParentFreeMemBlock block;
    GertTensorData tensor(64U, kOnDeviceHbm, 0, &block);
    probe.events[4U] = reinterpret_cast<uintptr_t>(&tensor);
    auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(block.freed));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(oom ? probe.allocation_failed : probe.allocation_succeeded));
    EXPECT_FALSE(probe.launch_submitted.load());
    EXPECT_FALSE(probe.guarded_free_done.load());
    EXPECT_EQ(probe.sync_calls.load(), 0U);
    probe.release_launch = true;
    if (!fail_launch) {
      EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.dispatch_tail_started));
      EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
      EXPECT_FALSE(probe.guarded_free_done.load());
      EXPECT_EQ(probe.sync_calls.load(), 0U);
    }
    probe.release_dispatch_tail = true;
    EXPECT_EQ(result.get(), fail_launch ? BranchDispatchProbe::kLaunchFailure : ACL_SUCCESS);
    EXPECT_EQ(probe.sync_calls.load(), oom && !fail_launch ? 1U : 0U);
    EXPECT_EQ(probe.guarded_free_done.load(), !fail_launch);
    EXPECT_EQ(tensor.GetAddr(), block.GetAddr());
  }
}

TEST_F(ControlFlowCodegenUT, RunsUpgradedParentFreeEarlyAndWaitsForDispatchExitOnlyOnOOM) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  DispatchPipelineFixture fixture;
  const auto free = BuildParentFreeProgram(fixture);
  auto &program = fixture.program;
  auto &main = program.main;
  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(program, 3U, runner, probe, generated));
  const auto generated_source = [](const ProgramBodyCodegenResult &result) {
    std::string text;
    for (const auto &artifact : result.artifacts) {
      text.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    }
    return text;
  };
  EXPECT_NE(generated_source(generated).find("\"parent_free\", \"FreeMemoryHoldAddr\""), std::string::npos);
  EXPECT_EQ(main.kernels[free].kernel_type, "FreeMemory");
  ProgramBodyCodegenOption serial_option;
  serial_option.model_name = "parent_free_serial";
  serial_option.interface_file_name = "parent_free_serial.h";
  serial_option.source_file_name = "parent_free_serial.cpp";
  serial_option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult serial;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, serial_option, serial), ge::SUCCESS);
  EXPECT_NE(generated_source(serial).find("\"parent_free\", \"FreeMemory\""), std::string::npos);
  EXPECT_EQ(generated_source(serial).find("&WaitForMainLaunchSubmissions"), std::string::npos);
  auto undispatched = program;
  undispatched.main.restored_launch_free_edges.clear();
  serial_option.thread_num = 3U;
  ASSERT_EQ(ProgramBodyCodegen().Generate(undispatched, serial_option, serial), ge::SUCCESS);
  EXPECT_NE(generated_source(serial).find("\"parent_free\", \"FreeMemory\""), std::string::npos);
  EXPECT_EQ(generated_source(serial).find("&WaitForMainLaunchSubmissions"), std::string::npos);

  RunParentFreeCases(probe, runner);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

ProgramInfo ConsecutiveIfProgram(bool pure_second_if) {
  DispatchPipelineFixture fixture;
  auto &program = fixture.program;
  auto &main = program.main;
  main.regions.resize(7U);
  program.chains.push_back(program.chains[3U]);
  program.chains.back().index = 4U;
  program.chains.back().symbol = 5U;
  fixture.Add(1U, "first_condition", "    *chains_[1U].GetPointer<uint32_t>() = 0U;\n", "CheckOutputShapesEmpty");
  const auto first_alloc = fixture.Add(
      2U, "first_allocation", "    chains_[2U].Set(reinterpret_cast<void *>(events[4U]), nullptr);\n", "AllocMemHbm");
  main.kernels[first_alloc].outputs = {{2U, "tensor_data", Om2ValueType::kGertTensorDataPtr}};
  fixture.Add(2U, "first_tiling", {}, "Tiling");
  fixture.AddLaunchFree(2U, DispatchProbeCall(0U, ProbeAction::kLaunch), DispatchProbeCall(0U, ProbeAction::kFree));
  fixture.Add(2U, "first_launch_tail", DispatchProbeCall(0U, ProbeAction::kWaitForDispatchTail), "LaunchH2DCopy");
  main.regions[0U].steps.push_back(control_flow_fixture::IfStep(1U, 1U, 2U, 3U));

  const auto parent_free = fixture.Add(0U, "parent_free", {}, "FreeMemory");
  auto &free = main.kernels[parent_free];
  free.impl_type = KernelImplType::kRunFuncImpl;
  free.output_policy = OutputCreatePolicy::kGraphBound;
  free.code_builder.reset();
  free.inputs = main.kernels[first_alloc].outputs;
  main.kernel_dependencies.push_back({first_alloc, parent_free});

  fixture.Add(4U, "second_condition",
              DispatchProbeCall(1U, ProbeAction::kRootReady) + "    *chains_[3U].GetPointer<uint32_t>() = 0U;\n",
              pure_second_if ? "CheckOutputShapesEmpty" : "SyncStream");
  fixture.Add(5U, "second_tiling", DispatchProbeCall(1U, ProbeAction::kBranchReady), "Tiling");
  const auto second_alloc =
      fixture.Add(5U, "second_allocation",
                  "    auto *data = chains_[2U].GetValue<gert::GertTensorData *>();\n"
                  "    if (data == nullptr || data->GetGertMemBlock() != nullptr || data->GetAddr() == nullptr) "
                  "{ return kFailed; }\n" +
                      DispatchProbeCall(1U, ProbeAction::kAllocateWithoutRelease) +
                      "    *chains_[4U].GetPointer<uint32_t>() = 1U;\n",
                  "AllocMemHbm");
  main.kernels[second_alloc].outputs = {{4U, "workspace", Om2ValueType::kUInt32T}};
  fixture.AddLaunchFree(5U, DispatchProbeCall(1U, ProbeAction::kSecondLaunch),
                        "    if (chains_[4U].GetValue<uint32_t>() != 1U) { return kFailed; }\n" +
                            DispatchProbeCall(1U, ProbeAction::kSecondWorkspaceFree));
  const auto workspace_free = main.regions[5U].steps.back().kernel_index;
  main.kernels[workspace_free].inputs = main.kernels[second_alloc].outputs;
  main.kernel_dependencies.push_back({second_alloc, workspace_free});
  main.regions[0U].steps.push_back(control_flow_fixture::IfStep(3U, 4U, 5U, 6U));
  main.regions[0U].step_control_dependencies = {{0U, 1U}, {0U, 2U}};
  return program;
}

TEST_F(ControlFlowCodegenUT, ExplicitDeviceOrderAllowsCrossIfPipelineAndPreservesOOMRecovery) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(ConsecutiveIfProgram(true), 3U, runner, probe, generated));
  std::string generated_source;
  for (const auto &artifact : generated.artifacts) {
    generated_source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  // Both the branch-local and the parent Free may make OOM recovery observe LAUNCH progress.
  EXPECT_NE(generated_source.find("MtRow{MtOp::kRunKernelImpl, 3U, 0U, 1U}"), std::string::npos);
  EXPECT_NE(generated_source.find("MtRow{MtOp::kRunBranchDispatch, 0U, 0U, 3U}"), std::string::npos);
  EXPECT_NE(generated_source.find("MtRow{MtOp::kRunKernelImpl, 9U, 0U, 0U}"), std::string::npos);
  for (const bool oom : {false, true}) {
    SCOPED_TRACE(oom);
    probe.Reset(oom, false, false);
    ParentFreeMemBlock block;
    GertTensorData tensor(64U, kOnDeviceHbm, 0, &block);
    probe.events[4U] = reinterpret_cast<uintptr_t>(&tensor);
    auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.branch_ready));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(block.freed));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(oom ? probe.allocation_failed : probe.allocation_succeeded));
    if (!oom) {
      EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.second_workspace_freed));
    }
    EXPECT_FALSE(probe.launch_submitted.load());
    EXPECT_FALSE(probe.second_launch_done.load());
    EXPECT_EQ(probe.sync_calls.load(), 0U);
    probe.release_launch = true;
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.dispatch_tail_started));
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    EXPECT_EQ(probe.sync_calls.load(), 0U);
    EXPECT_FALSE(probe.second_launch_done.load());
    probe.release_dispatch_tail = true;
    EXPECT_EQ(result.get(), ACL_SUCCESS);
    EXPECT_TRUE(probe.second_workspace_freed.load());
    EXPECT_TRUE(probe.second_launch_done.load());
    EXPECT_EQ(probe.sync_calls.load(), oom ? 1U : 0U);
    EXPECT_EQ(tensor.GetAddr(), block.GetAddr());
  }
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(ControlFlowCodegenUT, NonWhitelistedSecondIfConditionStillWaitsForUpstreamLaunch) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(ConsecutiveIfProgram(false), 3U, runner, probe, generated));
  probe.Reset(false, false, false);
  ParentFreeMemBlock block;
  GertTensorData tensor(64U, kOnDeviceHbm, 0, &block);
  probe.events[4U] = reinterpret_cast<uintptr_t>(&tensor);
  auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
  EXPECT_TRUE(BranchDispatchProbe::WaitUntil(block.freed));
  EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
  EXPECT_FALSE(probe.root_ready.load());
  EXPECT_FALSE(probe.branch_ready.load());
  EXPECT_FALSE(probe.allocation_succeeded.load());
  probe.release_launch = true;
  EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.dispatch_tail_started));
  EXPECT_FALSE(probe.root_ready.load());
  probe.release_dispatch_tail = true;
  EXPECT_EQ(result.get(), ACL_SUCCESS);
  EXPECT_TRUE(probe.root_ready.load());
  EXPECT_TRUE(probe.second_launch_done.load());
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

ge::graphStatus RunDirectContextProbe(KernelContext *ctx) {
  auto *events = ctx->GetInputValue<uint64_t *>(0U);
  const auto *info = static_cast<const KernelExtendInfo *>(ctx->GetContext()->kernel_extend_info);
  if ((events == nullptr) || (info == nullptr) || std::strcmp(info->GetKernelType(), "Om2DirectContextProbe") != 0) {
    return ge::GRAPH_FAILED;
  }
  const bool first = std::strcmp(info->GetKernelName(), "context_first") == 0;
  if (first && ((ctx->GetInputNum() != 2U) || (ctx->GetInputValue<uint64_t *>(1U) != events))) {
    return ge::GRAPH_FAILED;
  }
  events[first ? 0U : 1U] = reinterpret_cast<uintptr_t>(ctx);
  ++events[2];
  return events[3] == 0U ? ge::GRAPH_SUCCESS : ge::GRAPH_PARAM_INVALID;
}
REGISTER_KERNEL(Om2DirectContextProbe).RunFunc(RunDirectContextProbe);

void PrepareDirectSequentialProgram(ProgramInfo &program) {
  program.init = {};
  program.deinit = {};
  program.main = {};
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  program.main.kernels.resize(3U);
  program.main.kernels[0].execution_node_name = "context_second";
  program.main.kernels[1].execution_node_name = "context_first";
  for (size_t i = 0U; i < 2U; ++i) {
    auto &kernel = program.main.kernels[i];
    kernel.impl_type = KernelImplType::kRunFuncImpl;
    kernel.kernel_type = "Om2DirectContextProbe";
    kernel.inputs = {{0U, "events"}};
  }
  program.main.kernels[1].inputs.push_back({0U, "same_events"});
  program.main.kernels[2].execution_node_name = "skipped";
  program.main.kernels[2].kernel_type = "Om2NeverResolveEmpty";
  program.main.kernels[2].impl_type = KernelImplType::kEmptyImpl;
  control_flow_fixture::AddProbe(program.main, "direct_impl",
                                 "    events[4] = main_direct_steps_.size();\n"
                                 "    OM2_ASSERT_SUCCESS(static_cast<aclError>(events[5]));\n");
  control_flow_fixture::AddProbe(program.main, "fused_producer",
                                 "    *chains_[1U].GetPointer<uint64_t>() = 41U;\n"
                                 "    OM2_ASSERT_SUCCESS(static_cast<aclError>(events[6]));\n");
  program.main.kernels[4].outputs = {{1U, "intermediate"}};
  control_flow_fixture::AddProbe(program.main, "fused_consumer",
                                 "    events[7] = *chains_[1U].GetPointer<uint64_t>() + 1U;\n");
  program.main.kernels[5].inputs = {{1U, "intermediate"}};
  using control_flow_fixture::KernelStep;
  program.main.regions[0].steps = {KernelStep(1U), KernelStep(2U), KernelStep(0U), KernelStep(3U),
                                   KernelStep(2U), KernelStep(4U), KernelStep(5U)};
}

void ExpectDirectFailure(std::array<uint64_t, 8U> &events, ge::om2_test::GeneratedModelRunner &runner,
                         GertModelRunConfig &run, size_t event, uint64_t failure, aclError expected, uint32_t index) {
  events[event] = failure;
  const auto previous_result = events[7];
  events[7] = 0U;
  testing::internal::CaptureStderr();
  const auto ret = runner.Run(run);
  const auto error = testing::internal::GetCapturedStderr();
  EXPECT_EQ(ret, expected);
  EXPECT_EQ(events[7], 0U);
  EXPECT_NE(error.find("[OM2][ProgramBody] RunKernel failed, phase=1 index=" + std::to_string(index) +
                       " ret=" + std::to_string(expected) + "\n"),
            std::string::npos)
      << error;
  events[event] = 0U;
  events[7] = previous_result;
}

void CompileDirectSequentialProgram(ProgramInfo &program, GertModelDataFile &so) {
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "sequential_direct_steps";
  option.interface_file_name = option.model_name + ".h";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
}

TEST_F(ControlFlowCodegenUT, DirectSequentialStepsPreserveErrorsTraceAndContextLayout) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  auto program = BranchProgram(false);
  PrepareDirectSequentialProgram(program);
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDirectSequentialProgram(program, so));

  GertRuntimeStub runtime_stub;
  runtime_stub.GetSlogStub().SetLevel(DLOG_INFO);
  for (const auto *trace : {"0", "1"}) {
    ge::om2_test::ScopedEnvVar trace_env("GE_OM2_KERNEL_TRACE", trace);
    std::array<uint64_t, 8U> events{};
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    // Reuse the loaded SO across independent model instances.
    for (size_t cycle = 0U; cycle < 2U; ++cycle) {
      events.fill(0U);
      GertModelDynamicLoadConfig dynamic;
      dynamic.rt_session = events.data();
      GertModelLoadConfig load;
      load.dynamic_config = &dynamic;
      ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
      GertModelRunConfig run;
      runtime_stub.GetSlogStub().Clear();
      ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
      EXPECT_EQ(events[2], 2U);
      EXPECT_EQ(events[4], 3U);  // two registered functions and one group fused across the empty step
      EXPECT_EQ(events[7], 42U);
      EXPECT_NE(events[0], 0U);
      EXPECT_EQ(events[0] % alignof(std::max_align_t), 0U);
      const auto stride = sizeof(KernelContext) + 2U * sizeof(AsyncAnyValue *) + sizeof(KernelExtendInfo);
      const auto alignment = alignof(std::max_align_t);
      EXPECT_EQ(events[1], events[0] + (stride + alignment - 1U) / alignment * alignment);
      const auto begin_log = runtime_stub.GetSlogStub().FindLog(
          DLOG_INFO, "[KernelTrace][Begin][phase=1][index=1][context_first][func=0x");
      const auto end_log = runtime_stub.GetSlogStub().FindLog(DLOG_INFO, "[KernelTrace][context_first]");
      EXPECT_EQ(begin_log != -1, trace[0] == '1');
      EXPECT_EQ(end_log != -1, trace[0] == '1');

      ExpectDirectFailure(events, runner, run, 3U, 1U, ACL_ERROR_FAILURE, 1U);
      ExpectDirectFailure(events, runner, run, 5U, 456731U, 456731, 0x40000000U);
      ExpectDirectFailure(events, runner, run, 6U, 456732U, 456732, 0x40000000U);
      ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
      EXPECT_EQ(events[7], 42U);
      ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
    }
  }
}

TEST_F(ControlFlowCodegenUT, BoundedUnconnectedFusionExecutesEveryMemberAcrossRuns) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  auto program = BranchProgram(false);
  program.main = {};
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  for (uint32_t i = 0U; i < 35U; ++i) {
    control_flow_fixture::AddProbe(program.main, ("independent_" + std::to_string(i)).c_str(),
                                   "    ++events[4];\n    events[7] = main_direct_steps_.size();\n");
    program.main.regions[0].steps.push_back(control_flow_fixture::KernelStep(i));
  }
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O2 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "bounded_fusion";
  option.interface_file_name = "bounded_fusion.h";
  option.source_file_name = "bounded_fusion.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  std::array<uint64_t, 8U> events{};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  GertModelRunConfig run;
  for (uint64_t i = 1U; i <= 4U; ++i) {
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_EQ(events[4], 35U * i);
    EXPECT_EQ(events[7], 3U);
  }
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST(ControlFlowCollectorBoundaryUT, RejectsOfflineKnownSubgraphProcessLocalModel) {
  const auto graph_options = ge::GetThreadLocalContext().GetAllGraphOptions();
  ge::GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(ge::MODEL_FORMAT_OM)}});
  GertRuntimeStub runtime_stub;
  ge::ExecuteGraph graph("offline_known_subgraph");
  auto *node = graph.AddNode(std::make_shared<ge::OpDesc>("known_create", "DavinciModelCreate"));
  ASSERT_NE(node, nullptr);
  ProgramInfo program;
  runtime_stub.GetSlogStub().Clear();
  EXPECT_NE(ConstValueCollector().Collect(graph, ChainNormalizer{}, program), ge::GRAPH_SUCCESS);
  EXPECT_NE(runtime_stub.GetSlogStub().FindLog(DLOG_ERROR,
                                               "OM2 DavinciModelCreate known_create is only supported in online mode"),
            -1);
  ge::GetThreadLocalContext().SetGraphOption(graph_options);
}

}  // namespace
}  // namespace om2
}  // namespace gert
