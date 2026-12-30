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

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <functional>
#include <future>
#include <map>
#include <thread>
#include <cstdint>
#include <memory>
#include <string>
#include <stdexcept>
#include <utility>
#include <vector>

#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "common/helper/om2/om2_utils.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/program_body_codegen.h"
#include "exe_graph/lowering/buffer_pool.h"
#include "exe_graph/runtime/context_extend.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "exe_graph/runtime/tensor.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/memory/memory_kernel_code_builder.h"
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
#include "program_body_codegen_fixture.h"
#include "common/om2/dynamic_codegen/info_collect/exec_const_packer.h"
#include "generated_so_fixture.h"
#include "common/om2/dynamic_codegen/info_collect/const_value_collector.h"
#include "common/om2/dynamic_codegen/info_collect/chain_normalizer.h"

namespace gert {
namespace om2 {
namespace {
REGISTER_KERNEL(Om2InitializeControlSeed).RunFunc(control_flow_fixture::InitializeControlSeed);
REGISTER_KERNEL(Om2ReleaseControlSeed).RunFunc(control_flow_fixture::ReleaseControlSeed);
REGISTER_KERNEL(Om2SelectControlOuter).RunFunc(control_flow_fixture::SelectControlBranch<0U>);
REGISTER_KERNEL(Om2SelectControlInner).RunFunc(control_flow_fixture::SelectControlBranch<1U>);
REGISTER_KERNEL(Om2ObserveControlBranch0).RunFunc(control_flow_fixture::ObserveControlBranch<0U>);
REGISTER_KERNEL(Om2ObserveControlBranch1).RunFunc(control_flow_fixture::ObserveControlBranch<1U>);
REGISTER_KERNEL(Om2ObserveControlBranch2).RunFunc(control_flow_fixture::ObserveControlBranch<2U>);

using control_flow_fixture::BranchProgram;

using ControlFlowCodegenUT = ge::om2_test::DynamicPackageTest;

void GenerateAndRunBranches(const bool nested) {
  ProgramBodyCodegenOption option;
  option.model_name = nested ? "nested_branch_probe" : "branch_probe";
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

struct ControlAction;
struct ControlFrame {
  KernelContext *context;
  const ControlAction &action;
  uint64_t *Events() const {
    return context->GetInputValue<uint64_t *>(0U);
  }
  Chain &ChainAt(uint32_t id) const;
};
struct ControlAction {
  std::function<ge::graphStatus(ControlFrame &)> run;
  std::vector<uint32_t> inputs;
  std::vector<uint32_t> outputs;
  uint32_t kernel = kInvalidProgramIndex;
  uint32_t token = kInvalidProgramIndex;
  uint32_t events_chain = 0U;
};
Chain &ControlFrame::ChainAt(uint32_t id) const {
  const auto output = std::find(action.outputs.begin(), action.outputs.end(), id);
  if (output != action.outputs.end()) {
    return *context->GetOutput(static_cast<size_t>(output - action.outputs.begin()));
  }
  const auto input = std::find(action.inputs.begin(), action.inputs.end(), id);
  if (input == action.inputs.end()) {
    throw std::out_of_range("undeclared probe input chain");
  }
  return *const_cast<Chain *>(context->GetInput(static_cast<size_t>(input - action.inputs.begin())));
}
void MergeControlRefs(std::vector<uint32_t> &destination, const std::vector<uint32_t> &source) {
  for (const auto id : source) {
    if (std::find(destination.begin(), destination.end(), id) == destination.end()) {
      destination.push_back(id);
    }
  }
}
ControlAction MakeControlAction(std::function<ge::graphStatus(ControlFrame &)> run, std::vector<uint32_t> inputs = {},
                                std::vector<uint32_t> outputs = {}) {
  return {std::move(run), std::move(inputs), std::move(outputs)};
}
ControlAction operator+(ControlAction first, ControlAction second) {
  auto run = [before = std::move(first.run), after = std::move(second.run)](ControlFrame &frame) {
    const auto status = before ? before(frame) : ge::GRAPH_SUCCESS;
    return status == ge::GRAPH_SUCCESS && after ? after(frame) : status;
  };
  MergeControlRefs(first.inputs, second.inputs);
  MergeControlRefs(first.outputs, second.outputs);
  first.run = std::move(run);
  return first;
}
ge::graphStatus RunControlAction(KernelContext *context) {
  const auto *events = context->GetInputValue<uint64_t *>(0U);
  const auto *actions = reinterpret_cast<const std::vector<ControlAction> *>(events[5U]);
  const auto index = context->GetInputValue<size_t>(context->GetInputNum() - 1U);
  if (actions == nullptr || index >= actions->size()) {
    return ge::GRAPH_PARAM_INVALID;
  }
  const auto &action = (*actions)[index];
  ControlFrame frame{context, action};
  try {
    return action.run ? action.run(frame) : ge::GRAPH_SUCCESS;
  } catch (const std::out_of_range &error) {
    ADD_FAILURE() << error.what();
    return ge::GRAPH_FAILED;
  }
}
REGISTER_KERNEL(Om2ControlDispatchProbe).RunFunc(RunControlAction);

TEST_F(ControlFlowCodegenUT, MissingProbeChainStopsBeforeReadingAnyInputToken) {
  bool continued = false;
  auto action = MakeControlAction([&](ControlFrame &frame) {
    (void)frame.ChainAt(123U);
    continued = true;
    return ge::GRAPH_SUCCESS;
  });
  ControlFrame frame{nullptr, action};
  EXPECT_THROW(action.run(frame), std::out_of_range);
  EXPECT_FALSE(continued);
}

void AddDispatchProbe(ProgramInfo &program, std::vector<ControlAction> &actions, const char *name,
                      ControlAction action) {
  KernelProgramInfo kernel;
  kernel.execution_node_name = "Om2DispatchProbe_" + std::to_string(actions.size()) + "_" + name;
  kernel.kernel_type = "Om2ControlDispatchProbe";
  kernel.impl_type = KernelImplType::kRunFuncImpl;
  kernel.output_policy = OutputCreatePolicy::kTemporary;
  action.kernel = static_cast<uint32_t>(program.main.kernels.size());
  actions.push_back(std::move(action));
  program.main.kernels.push_back(std::move(kernel));
}
void BindControlActions(ProgramInfo &program, std::vector<ControlAction> &actions) {
  if (actions.empty() || actions.front().token != kInvalidProgramIndex) {
    return;
  }
  ExecConstPacker packer;
  for (size_t i = 0U; i < actions.size(); ++i) {
    auto &action = actions[i];
    auto &kernel = program.main.kernels[action.kernel];
    // These cases deliberately execute the native FreeMemory implementation.
    if (kernel.kernel_type == "FreeMemory") {
      continue;
    }
    std::vector<uint32_t> inputs{action.events_chain};
    MergeControlRefs(inputs, action.inputs);
    for (const auto &port : kernel.inputs) {
      MergeControlRefs(inputs, {port.chain_index});
    }
    for (const auto &port : kernel.outputs) {
      MergeControlRefs(action.outputs, {port.chain_index});
    }
    action.inputs = std::move(inputs);
    kernel.inputs.clear();
    kernel.outputs.clear();
    for (const auto id : action.inputs) {
      kernel.inputs.push_back({id, Om2ValueType::kVoidPtr});
    }
    for (const auto id : action.outputs) {
      kernel.outputs.push_back({id, Om2ValueType::kVoidPtr});
    }
    if (action.token == kInvalidProgramIndex) {
      action.token = static_cast<uint32_t>(program.chains.size());
      program.chains.push_back({action.token, ChainSourceKind::kConstant});
      EXPECT_EQ(packer.Add(action.token, &i, sizeof(i), false), ge::GRAPH_SUCCESS);
    }
    kernel.inputs.push_back({action.token, Om2ValueType::kSizeT});
  }
  EXPECT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
}

// Only the function changes. Real launch/memory classifications remain intact for planning.
class ScopedControlKernelProbes {
 public:
  ScopedControlKernelProbes() {
    auto &registry = KernelRegistry::GetInstance();
    for (const char *type : {"LaunchH2DCopy", "FreeMemHbmHoldAddr", "AllocMemHbm", "EnsureTensorAtOutMemory",
                             "CheckOutputShapesEmpty", "Tiling", "SyncStream"}) {
      const auto *original = registry.FindKernelInfo(type);
      if (original == nullptr) {
        continue;
      }
      originals_.emplace_back(type, *original);
      OriginalFunctions()[type] = original->func.run_func;
      auto replacement = *original;
      replacement.func.run_func = Dispatch;
      registry.RegisterKernel(type, std::move(replacement));
    }
  }
  ~ScopedControlKernelProbes() {
    for (const auto &entry : originals_) {
      KernelRegistry::GetInstance().RegisterKernel(entry.first, entry.second);
      OriginalFunctions().erase(entry.first);
    }
  }

 private:
  static std::map<std::string, KernelRegistry::KernelFunc> &OriginalFunctions() {
    static std::map<std::string, KernelRegistry::KernelFunc> functions;
    return functions;
  }
  static ge::graphStatus Dispatch(KernelContext *context) {
    const auto *info = static_cast<const KernelExtendInfo *>(context->GetContext()->kernel_extend_info);
    if (std::strncmp(info->GetKernelName(), "Om2DispatchProbe_", 17U) == 0) {
      return RunControlAction(context);
    }
    const auto original = OriginalFunctions().find(info->GetKernelType());
    return original != OriginalFunctions().end() && original->second != nullptr ? original->second(context)
                                                                                : ge::GRAPH_PARAM_INVALID;
  }
  std::vector<std::pair<std::string, KernelRegistry::KernelInfo>> originals_;
};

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

  std::vector<ControlAction> actions;
  std::atomic<aclError> source_error{ACL_SUCCESS};

  void Reset(bool oom, bool fail_launch, bool fail_condition) {
    source_error = ACL_SUCCESS;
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
    launch_started = false;
    sync_calls = 0U;
    root_ready = false;
    branch_ready = false;
    guarded_free_done = false;
    selector_started = false;
    dispatch_tail_started = false;
    release_dispatch_tail = false;
    second_launch_done = false;
    second_workspace_freed = false;
    tensor_free_calls = 0U;
    for (auto &calls : branch_calls) {
      calls = 0U;
    }
  }

  static aclError Invoke(void *context, uint32_t branch, uint32_t operation) {
    auto *probe = static_cast<BranchDispatchProbe *>(context);
    const auto ret = probe->Run(branch, static_cast<ProbeAction>(operation));
    if (ret != ACL_SUCCESS) {
      aclError expected = ACL_SUCCESS;
      (void)probe->source_error.compare_exchange_strong(expected, ret);
    }
    return ret;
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

  std::array<uint64_t, 6U> events = {reinterpret_cast<uintptr_t>(&Invoke), reinterpret_cast<uintptr_t>(this)};
  std::array<std::atomic<uint32_t>, 2U> branch_calls{};
  std::atomic<uint32_t> sync_calls{0U};
  std::atomic<bool> allocation_failed{false};
  std::atomic<bool> release_launch{false};
  std::atomic<bool> free_done{false};
  std::atomic<bool> launch_submitted{false};
  std::atomic<bool> launch_started{false};
  std::atomic<bool> root_ready{false};
  std::atomic<bool> branch_ready{false};
  std::atomic<bool> guarded_free_done{false};
  std::atomic<bool> selector_started{false};
  std::atomic<bool> allocation_succeeded{false};
  std::atomic<bool> dispatch_tail_started{false};
  std::atomic<bool> release_dispatch_tail{false};
  std::atomic<bool> second_launch_done{false};
  std::atomic<bool> second_workspace_freed{false};
  std::atomic<uint32_t> tensor_free_calls{0U};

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

  aclError RunAllocation(ProbeAction) {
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
    return static_cast<aclError>(allocator.Finalize());
  }

  aclError Run(uint32_t branch, ProbeAction action) {
    if (action == ProbeAction::kCondition) {
      return fail_condition_ ? kConditionFailure : ACL_SUCCESS;
    }
    ++branch_calls[branch];
    switch (action) {
      case ProbeAction::kLaunch:
        launch_started = true;
        if (!WaitUntil(release_launch)) {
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

  ScopedControlKernelProbes kernel_probes_;
  bool force_oom_ = false;
  bool fail_launch_ = false;
  bool fail_condition_ = false;
  bool synchronized_ = false;
  int allocator_stream_ = 0;
};

ControlAction DispatchProbeCall(uint32_t branch, ProbeAction action) {
  return MakeControlAction([branch, action](ControlFrame &frame) {
    auto *events = frame.Events();
    const auto ret =
        BranchDispatchProbe::Invoke(reinterpret_cast<void *>(events[1]), branch, static_cast<uint32_t>(action));
    return ret == ACL_SUCCESS ? ge::GRAPH_SUCCESS : ge::GRAPH_FAILED;
  });
}

uint32_t AddDispatchBranch(ProgramInfo &program, std::vector<ControlAction> &actions, uint32_t branch) {
  using control_flow_fixture::KernelStep;
  auto &steps = program.main.regions[2U + branch].steps;
  steps.clear();
  if (branch == 1U) {
    steps.push_back(KernelStep(static_cast<uint32_t>(program.main.kernels.size())));
    AddDispatchProbe(program, actions, "dispatch_launch_prefix", DispatchProbeCall(branch, ProbeAction::kBeforeLaunch));
    program.main.kernels.back().kernel_type = "LaunchH2DCopy";
  }
  const auto launch = static_cast<uint32_t>(program.main.kernels.size());
  AddDispatchProbe(program, actions, "dispatch_launch", DispatchProbeCall(branch, ProbeAction::kLaunch));
  program.main.kernels.back().kernel_type = "LaunchH2DCopy";
  AddDispatchProbe(program, actions, "dispatch_free",
                   DispatchProbeCall(branch, ProbeAction::kFree) + MakeControlAction(
                                                                       [branch](ControlFrame &frame) {
                                                                         *frame.ChainAt(2U).GetPointer<uint32_t>() =
                                                                             10U + branch;
                                                                         return ge::GRAPH_SUCCESS;
                                                                       },
                                                                       {}, {2U}));
  program.main.kernels.back().kernel_type = "FreeMemHbmHoldAddr";
  AddDispatchProbe(program, actions, "dispatch_allocate", DispatchProbeCall(branch, ProbeAction::kAllocate));
  program.main.kernels.back().kernel_type = "AllocMemHbm";
  steps.insert(steps.end(), {KernelStep(launch), KernelStep(launch + 1U), KernelStep(launch + 2U)});
  if (branch == 0U) {
    // Keep the Launch lane below branch 1's target until branch 0's allocation finishes.
    steps.push_back(KernelStep(static_cast<uint32_t>(program.main.kernels.size())));
    AddDispatchProbe(program, actions, "dispatch_launch_tail",
                     DispatchProbeCall(branch, ProbeAction::kAfterAllocation));
    program.main.kernels.back().kernel_type = "LaunchH2DCopy";
  }
  program.main.kernel_dependencies.insert(program.main.kernel_dependencies.end(),
                                          {{launch, launch + 1U}, {launch + 1U, launch + 2U}});
  program.main.restored_launch_free_edges.push_back({launch, launch + 1U});
  return launch + 1U;
}

ProgramInfo DispatchProgram(BranchDispatchProbe &probe) {
  using control_flow_fixture::KernelStep;
  auto program = BranchProgram(false);
  program.init = {};
  program.deinit = {};
  program.main.kernels.clear();
  AddDispatchProbe(program, probe.actions, "dispatch_condition",
                   DispatchProbeCall(0U, ProbeAction::kCondition) + MakeControlAction(
                                                                        [](ControlFrame &frame) {
                                                                          auto *events = frame.Events();
                                                                          *frame.ChainAt(1U).GetPointer<uint32_t>() =
                                                                              static_cast<uint32_t>(events[2]);
                                                                          return ge::GRAPH_SUCCESS;
                                                                        },
                                                                        {}, {1U}));
  std::vector<uint32_t> frees;
  for (uint32_t branch = 0U; branch < 2U; ++branch) {
    frees.push_back(AddDispatchBranch(program, probe.actions, branch));
  }
  AddDispatchProbe(program, probe.actions, "dispatch_continuation",
                   MakeControlAction(
                       [](ControlFrame &frame) {
                         auto *events = frame.Events();
                         events[3] = frame.ChainAt(2U).GetValue<uint32_t>();
                         return ge::GRAPH_SUCCESS;
                       },
                       {2U}, {}));
  const auto consumer = static_cast<uint32_t>(program.main.kernels.size() - 1U);
  program.main.regions[0].steps.push_back(KernelStep(consumer));
  for (const auto free : frees) {
    program.main.kernel_dependencies.push_back({free, consumer});
  }
  BindControlActions(program, probe.actions);
  probe.events[5U] = reinterpret_cast<uintptr_t>(&probe.actions);
  return program;
}

void CheckUnsubmittedRecovery(BranchDispatchProbe &probe, bool oom) {
  EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.free_done));
  // Logical Free can proceed. Only actual MEMORY pressure waits for submission.
  if (oom) {
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.allocation_failed));
    EXPECT_FALSE(probe.allocation_succeeded.load());
  } else {
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.allocation_succeeded));
    EXPECT_FALSE(probe.allocation_failed.load());
  }
  EXPECT_FALSE(probe.launch_submitted.load());
  EXPECT_EQ(probe.sync_calls.load(), 0U);
}

void RunDispatchCase(BranchDispatchProbe &probe, ge::om2_test::GeneratedModelRunner &runner, uint32_t selection,
                     bool oom, bool fail_launch, bool fail_condition, aclError expected) {
  SCOPED_TRACE(selection);
  probe.Reset(oom, fail_launch, fail_condition);
  probe.events[2] = selection;
  auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
  const bool runs_branch = !fail_condition && selection < 2U;
  if (runs_branch) {
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.launch_started));
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    CheckUnsubmittedRecovery(probe, oom);
  }
  probe.release_launch = true;
  EXPECT_EQ(result.get(), expected == ACL_SUCCESS ? ACL_SUCCESS : ACL_ERROR_FAILURE);
  EXPECT_EQ(probe.source_error.load(), (fail_launch || fail_condition) ? expected : ACL_SUCCESS);
  const bool success = expected == ACL_SUCCESS;
  for (size_t branch = 0U; branch < probe.branch_calls.size(); ++branch) {
    const auto calls = !runs_branch || selection != branch ? 0U : fail_launch && branch == 0U ? 3U : 4U;
    EXPECT_EQ(probe.branch_calls[branch].load(), calls);
  }
  EXPECT_EQ(probe.free_done.load(), runs_branch);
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
    const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", std::to_string(threads).c_str());
    GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
    BranchDispatchProbe probe;
    ProgramBodyCodegenOption option;
    option.model_name = "branch_dispatch_probe_" + std::to_string(threads);
    option.source_file_name = option.model_name + ".cpp";
    option.makefile_file_name = "Makefile";
    option.reserved_thread_num = threads;
    ProgramBodyCodegenResult generated;
    auto program = DispatchProgram(probe);
    ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, generated), ge::SUCCESS);
    GertModelDataFile so;
    ASSERT_EQ(ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so,
                                                    false),
              ge::SUCCESS);
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = probe.events.data();
    dynamic.exec_const_data = program.exec_const_blob.data();
    dynamic.exec_const_size = program.exec_const_blob.size();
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
  std::vector<ControlAction> actions;

  DispatchPipelineFixture() {
    program.init = {};
    program.deinit = {};
    program.main.kernels.clear();
    for (auto &region : program.main.regions) {
      region.steps.clear();
    }
  }

  uint32_t Add(uint32_t region, const char *name, ControlAction body, const char *type = "Om2ControlDispatchProbe") {
    const auto kernel = static_cast<uint32_t>(program.main.kernels.size());
    AddDispatchProbe(program, actions, name, std::move(body));
    program.main.kernels.back().kernel_type = type;
    program.main.regions[region].steps.push_back(control_flow_fixture::KernelStep(kernel));
    return kernel;
  }

  void AddLaunchFree(uint32_t region, ControlAction launch_body, ControlAction free_body) {
    const auto launch = Add(region, "pipeline_launch", launch_body, "LaunchH2DCopy");
    const auto free = Add(region, "pipeline_free", free_body, "FreeMemHbmHoldAddr");
    program.main.restored_launch_free_edges.push_back({launch, free});
    program.main.kernel_dependencies.push_back({launch, free});
  }
};

void AddParentFreeEvidence(ProgramBodyCodegenResult &generated) {
  for (auto &artifact : generated.artifacts) {
    if (std::string(GertGetStr(artifact.file_name)) != "runtime/om2_dyn_runtime.cc") {
      continue;
    }
    std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    source += R"PROBE(
extern "C" OM2_EXPORT uint32_t Om2ParentFreeEvidence(GertModelHandle handle, uint32_t index, const char *name) {
  auto &runtime = om2::AsRuntime(*static_cast<om2::Runtime *>(handle));
  const auto &original = om2::kModelPlans.multithread->model->program.main;
  const auto &selected = runtime.kOm2Model.program.main;
  if (index >= original.size || index >= selected.size) { return 0U; }
  const auto source = original[index];
  const auto bound = selected[index];
  return (std::strcmp(source.execution_node_name, name) == 0 ? 1U : 0U) |
         (std::strcmp(source.kernel_type, "FreeMemory") == 0 ? 2U : 0U) |
         (std::strcmp(bound.execution_node_name, name) == 0 ? 4U : 0U) |
         (std::strcmp(bound.kernel_type, "FreeMemoryHoldAddr") == 0 ? 8U : 0U);
}
)PROBE";
    artifact.data = GertMakeFileData(source.data(), source.size());
    artifact.data_size = source.size();
    return;
  }
  FAIL() << "Generated runtime TU is missing";
}

void LoadDispatchPipeline(DispatchPipelineFixture &fixture, size_t threads, ge::om2_test::GeneratedModelRunner &runner,
                          BranchDispatchProbe &probe, ProgramBodyCodegenResult &generated,
                          bool inspect_parent_free = false) {
  BindControlActions(fixture.program, fixture.actions);
  auto &program = fixture.program;
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", std::to_string(threads).c_str());
  probe.events[5U] = reinterpret_cast<uintptr_t>(&fixture.actions);
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig",
        "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
        "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "dispatch_pipeline_" + std::to_string(threads);
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  option.reserved_thread_num = threads;
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, generated), ge::SUCCESS);
  if (inspect_parent_free) {
    ASSERT_NO_FATAL_FAILURE(AddParentFreeEvidence(generated));
  }
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = probe.events.data();
  dynamic.exec_const_data = program.exec_const_blob.data();
  dynamic.exec_const_size = program.exec_const_blob.size();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
}

void BuildIndependentIfProgram(DispatchPipelineFixture &fixture) {
  fixture.program.main.regions.resize(6U);
  fixture.Add(1U, "pipeline_condition",
              MakeControlAction(
                  [](ControlFrame &frame) {
                    *frame.ChainAt(1U).GetPointer<uint32_t>() = 0U;
                    return ge::GRAPH_SUCCESS;
                  },
                  {}, {1U}));
  fixture.AddLaunchFree(2U, DispatchProbeCall(0U, ProbeAction::kLaunch), DispatchProbeCall(0U, ProbeAction::kFree));
  fixture.program.main.regions[0U].steps.push_back(control_flow_fixture::IfStep(1U, 1U, 2U, 3U));
  fixture.Add(0U, "independent_root", DispatchProbeCall(0U, ProbeAction::kRootReady));
  const auto selector = fixture.Add(0U, "second_selector",
                                    MakeControlAction(
                                        [](ControlFrame &frame) {
                                          *frame.ChainAt(3U).GetPointer<uint32_t>() = 0U;
                                          return ge::GRAPH_SUCCESS;
                                        },
                                        {}, {3U}));
  fixture.program.main.kernels[selector].outputs = {{3U, Om2ValueType::kUInt32T}};
  fixture.program.main.regions[0U].steps.push_back(control_flow_fixture::IfStep(3U, kInvalidProgramIndex, 4U, 5U));
  fixture.Add(4U, "independent_branch", DispatchProbeCall(1U, ProbeAction::kBranchReady));
  fixture.Add(4U, "downstream_allocation", DispatchProbeCall(1U, ProbeAction::kAllocateWithoutRelease), "AllocMemHbm");
  fixture.AddLaunchFree(4U, {}, {});
  fixture.Add(0U, "guarded_free", DispatchProbeCall(0U, ProbeAction::kGuardedFree), "FreeMemHbmHoldAddr");
  fixture.program.main.regions[0U].step_control_dependencies = {{0U, 4U}};
}

TEST_F(ControlFlowCodegenUT, IndependentIfWorkOverlapsLaunchWhileRecoveryAndControlEdgesWait) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  DispatchPipelineFixture fixture;
  ASSERT_NO_FATAL_FAILURE(BuildIndependentIfProgram(fixture));

  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(fixture, 3U, runner, probe, generated));
  for (const bool oom : {false, true}) {
    SCOPED_TRACE(oom);
    probe.Reset(oom, false, false);
    auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.launch_started));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.root_ready));
    CheckUnsubmittedRecovery(probe, oom);
    EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    EXPECT_FALSE(probe.launch_submitted.load());
    EXPECT_FALSE(probe.guarded_free_done.load());
    EXPECT_EQ(probe.sync_calls.load(), 0U);
    probe.release_launch = true;
    EXPECT_EQ(result.get(), ACL_SUCCESS);
    EXPECT_TRUE(probe.root_ready.load());
    EXPECT_TRUE(probe.branch_ready.load());
    EXPECT_TRUE(probe.free_done.load());
    EXPECT_TRUE(probe.guarded_free_done.load());
    EXPECT_EQ(probe.sync_calls.load(), oom ? 1U : 0U);
  }
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

void InitializeCrossLaneSelector(DispatchPipelineFixture &fixture) {
  auto &program = fixture.program;
  auto &main = program.main;
  for (uint32_t chain = 4U; chain <= 7U; ++chain) {
    program.chains.push_back(program.chains[2U]);
    program.chains.back().index = chain;
  }
  const auto initial = fixture.Add(0U, "invalid_selector_initial_value",
                                   MakeControlAction(
                                       [](ControlFrame &frame) {
                                         auto *events = frame.Events();
                                         *frame.ChainAt(1U).GetPointer<uint32_t>() = 2U;
                                         frame.ChainAt(6U).Set(reinterpret_cast<void *>(events[4U]), nullptr);
                                         *frame.ChainAt(7U).GetPointer<uint32_t>() = 9U;
                                         return ge::GRAPH_SUCCESS;
                                       },
                                       {}, {1U, 6U, 7U}));
  const auto selector = fixture.Add(0U, "selector_on_lane_three",
                                    DispatchProbeCall(0U, ProbeAction::kWaitForSelectorRelease) +
                                        MakeControlAction(
                                            [](ControlFrame &frame) {
                                              if (*frame.ChainAt(1U).GetPointer<uint32_t>() != 2U) {
                                                return ge::GRAPH_FAILED;
                                              }
                                              *frame.ChainAt(1U).GetPointer<uint32_t>() = 0U;
                                              return ge::GRAPH_SUCCESS;
                                            },
                                            {}, {1U}));
  main.kernels[selector].outputs = {{1U, Om2ValueType::kUInt32T}};
  main.kernel_dependencies.push_back({initial, selector});
}

uint32_t AddCrossLanePointChain(DispatchPipelineFixture &fixture) {
  auto &main = fixture.program.main;
  const auto add_point = [&](const char *name, const std::vector<uint32_t> &inputs,
                             const std::vector<uint32_t> &outputs) {
    auto kernel = program_body_fixture::PointKernel(inputs, outputs);
    kernel.kernel_type = "Om2NormalTensorPoint";
    kernel.execution_node_name = name;
    const uint32_t index = static_cast<uint32_t>(main.kernels.size());
    main.kernels.push_back(std::move(kernel));
    main.regions[0U].steps.push_back(control_flow_fixture::KernelStep(index));
    return index;
  };
  const auto producer = add_point("observed_producer", {6U, 7U}, {4U, 2U});
  fixture.Add(0U, "lane_two_middle", {});
  const auto consumer = add_point("fusable_consumer", {4U}, {5U});
  fixture.Add(0U, "lane_two_tail", {});
  KernelProgramInfo free_tensor;
  free_tensor.kernel_type = "Om2NormalTensorRelease";
  free_tensor.execution_node_name = "fusable_tail";
  free_tensor.impl_type = KernelImplType::kCodegenImpl;
  free_tensor.inputs = {{5U, Om2ValueType::kVoidPtr}};
  free_tensor.code_builder = CreateFreeTensorMemoryCodeBuilder(5U);
  const auto tail = static_cast<uint32_t>(main.kernels.size());
  main.kernels.push_back(std::move(free_tensor));
  main.regions[0U].steps.push_back(control_flow_fixture::KernelStep(tail));

  main.kernel_dependencies.insert(main.kernel_dependencies.end(), {{producer, consumer}, {consumer, tail}});
  return producer;
}

void BuildCrossLaneSelectorProgram(DispatchPipelineFixture &fixture) {
  InitializeCrossLaneSelector(fixture);
  auto &main = fixture.program.main;
  fixture.Add(0U, "lane_two_prefix", {});
  const auto producer = AddCrossLanePointChain(fixture);

  main.regions[0U].steps.push_back(control_flow_fixture::IfStep(1U, kInvalidProgramIndex, 2U, 3U));
  const auto memory = fixture.Add(2U, "observes_lane_three_progress",
                                  MakeControlAction(
                                      [](ControlFrame &frame) {
                                        if (frame.ChainAt(2U).GetValue<uint32_t>() != 9U) {
                                          return ge::GRAPH_FAILED;
                                        }
                                        return ge::GRAPH_SUCCESS;
                                      },
                                      {2U}, {}) +
                                      DispatchProbeCall(0U, ProbeAction::kBranchReady),
                                  "AllocMemHbm");
  main.kernels[memory].inputs = {main.kernels[producer].outputs.back()};
  main.kernel_dependencies.push_back({producer, memory});
  fixture.AddLaunchFree(2U, {}, {});
  fixture.Add(3U, "wrong_selector", MakeControlAction([](ControlFrame &) { return ge::GRAPH_FAILED; }, {}, {}));
}

ge::graphStatus WaitForBranchTensorRelease(void *address, TensorOperateType operation, void **) {
  if (operation != kFreeTensor) {
    return ge::GRAPH_SUCCESS;
  }
  auto *probe = static_cast<BranchDispatchProbe *>(address);
  if (!BranchDispatchProbe::WaitUntil(probe->branch_ready)) {
    return ge::GRAPH_FAILED;
  }
  ++probe->tensor_free_calls;
  return ge::GRAPH_SUCCESS;
}

TEST_F(ControlFlowCodegenUT, CrossLaneSelectorAndBranchWaitPreserveObservableRootProgress) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  DispatchPipelineFixture fixture;
  BuildCrossLaneSelectorProgram(fixture);
  auto &program = fixture.program;
  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(fixture, 4U, runner, probe, generated));
  std::string generated_source;
  for (const auto &artifact : generated.artifacts) {
    generated_source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  EXPECT_EQ(generated_source.find("main_fused_w"), std::string::npos);
  ::om2::multithread::MultiThreadSchedule selector_schedule;
  ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(program, 4U, selector_schedule));
  ASSERT_EQ(selector_schedule.worker_types.size(), 4U);
  ASSERT_FALSE(selector_schedule.dispatches.empty());
  probe.Reset(false, false, false);
  Tensor tensor;
  tensor.SetData(TensorData(&probe, WaitForBranchTensorRelease, sizeof(probe), kOnHost));
  probe.events[4U] = reinterpret_cast<uintptr_t>(&tensor);
  auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
  EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.selector_started));
  EXPECT_EQ(result.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
  EXPECT_FALSE(probe.branch_ready.load());
  probe.release_launch = true;
  EXPECT_EQ(result.get(), ACL_SUCCESS);
  EXPECT_TRUE(probe.branch_ready.load());
  EXPECT_EQ(probe.tensor_free_calls.load(), 1U);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

class ParentFreeMemBlock final : public GertMemBlock {
 public:
  void Free(int64_t) override {
    // Retire into this test cache; the block stays alive through Run completion.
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
  const auto producer = fixture.Add(0U, "parent_device_allocation",
                                    MakeControlAction(
                                        [](ControlFrame &frame) {
                                          auto *events = frame.Events();
                                          frame.ChainAt(2U).Set(reinterpret_cast<void *>(events[4U]), nullptr);
                                          return ge::GRAPH_SUCCESS;
                                        },
                                        {}, {2U}),
                                    "AllocMemHbm");
  main.kernels[producer].outputs = {{2U, Om2ValueType::kGertTensorDataPtr}};
  fixture.Add(1U, "condition",
              MakeControlAction(
                  [](ControlFrame &frame) {
                    *frame.ChainAt(1U).GetPointer<uint32_t>() = 0U;
                    return ge::GRAPH_SUCCESS;
                  },
                  {}, {1U}));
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
                  MakeControlAction(
                      [](ControlFrame &frame) {
                        auto *data = frame.ChainAt(2U).GetValue<gert::GertTensorData *>();
                        if (data == nullptr || data->GetGertMemBlock() != nullptr || data->GetAddr() == nullptr) {
                          return ge::GRAPH_FAILED;
                        }
                        return ge::GRAPH_SUCCESS;
                      },
                      {2U}, {}) +
                      DispatchProbeCall(0U, ProbeAction::kAllocateWithoutRelease),
                  "AllocMemHbm");
  main.kernels[allocate].inputs = main.kernels[producer].outputs;
  fixture.Add(0U, "guarded_output", DispatchProbeCall(0U, ProbeAction::kGuardedFree), "EnsureTensorAtOutMemory");
  main.regions[0U].step_control_dependencies = {{1U, 2U}, {1U, 4U}};

  return free;
}

void CheckParentFreeBinding(ge::om2_test::GeneratedModelRunner &runner, const ProgramInfo &program,
                            BranchDispatchProbe &probe, uint32_t index) {
  const auto load = runner.GetSymbol<decltype(&GertModelLoad)>("GertModelLoad");
  const auto unload = runner.GetSymbol<decltype(&GertModelUnload)>("GertModelUnload");
  const auto evidence =
      runner.GetSymbol<uint32_t (*)(GertModelHandle, uint32_t, const char *)>("Om2ParentFreeEvidence");
  ASSERT_NE(load, nullptr);
  ASSERT_NE(unload, nullptr);
  ASSERT_NE(evidence, nullptr);
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", "3");
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = probe.events.data();
  dynamic.exec_const_data = program.exec_const_blob.data();
  dynamic.exec_const_size = program.exec_const_blob.size();
  GertModelLoadConfig config;
  config.dynamic_config = &dynamic;
  GertModelLoadOutput output;
  GertModelHandle handle = nullptr;
  ASSERT_EQ(load(&config, &handle, &output), ACL_SUCCESS);
  EXPECT_EQ(evidence(handle, index, program.main.kernels[index].execution_node_name.c_str()), 15U);
  GertModelUnloadConfig unload_config;
  GertModelUnloadOutput unload_output;
  EXPECT_EQ(unload(handle, &unload_config, &unload_output), ACL_SUCCESS);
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
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.launch_started));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(block.freed));
    CheckUnsubmittedRecovery(probe, oom);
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
    EXPECT_EQ(result.get(), fail_launch ? ACL_ERROR_FAILURE : ACL_SUCCESS);
    EXPECT_EQ(probe.source_error.load(), fail_launch ? BranchDispatchProbe::kLaunchFailure : ACL_SUCCESS);
    EXPECT_EQ(probe.sync_calls.load(), oom && !fail_launch ? 1U : 0U);
    EXPECT_EQ(probe.guarded_free_done.load(), !fail_launch);
    if (!fail_launch) {
      EXPECT_TRUE(block.freed.load());
    }
    EXPECT_EQ(tensor.GetAddr(), block.GetAddr());
  }
}

TEST_F(ControlFlowCodegenUT, GuardsUnknownParentFreeUntilLaunchAndDispatchExit) {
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
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(fixture, 3U, runner, probe, generated, true));
  ASSERT_NO_FATAL_FAILURE(CheckParentFreeBinding(runner, program, probe, free));
  const auto generated_source = [](const ProgramBodyCodegenResult &result) {
    std::string text;
    for (const auto &artifact : result.artifacts) {
      text.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    }
    return text;
  };
  // The runtime probe decodes the generated view and checks the selected HoldAddr override.
  ::om2::multithread::MultiThreadSchedule parent_schedule;
  ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(program, 3U, parent_schedule));
  EXPECT_TRUE(parent_schedule.RequiresSubmissionWait());
  EXPECT_NE(std::find(parent_schedule.hold_overrides.begin(), parent_schedule.hold_overrides.end(), free),
            parent_schedule.hold_overrides.end());
  EXPECT_EQ(main.kernels[free].kernel_type, "FreeMemory");
  ProgramBodyCodegenOption serial_option;
  serial_option.model_name = "parent_free_serial";
  serial_option.source_file_name = "parent_free_serial.cpp";
  serial_option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult serial;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, serial_option, serial), ge::SUCCESS);
  EXPECT_NE(generated_source(serial).find("parent_free\", \"FreeMemory\""), std::string::npos);
  EXPECT_EQ(generated_source(serial).find("#define OM2_RUNTIME_HAS_MT 1"), std::string::npos);
  auto undispatched = program;
  undispatched.main.restored_launch_free_edges.clear();
  serial_option.reserved_thread_num = 3U;
  ASSERT_EQ(ProgramBodyCodegen().Generate(undispatched, serial_option, serial), ge::SUCCESS);
  EXPECT_NE(generated_source(serial).find("parent_free\", \"FreeMemory\""), std::string::npos);
  EXPECT_EQ(generated_source(serial).find("#define OM2_RUNTIME_HAS_MT 1"), std::string::npos);

  RunParentFreeCases(probe, runner);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

void AddFirstConsecutiveIf(DispatchPipelineFixture &fixture) {
  auto &main = fixture.program.main;
  fixture.Add(1U, "first_condition",
              MakeControlAction(
                  [](ControlFrame &frame) {
                    *frame.ChainAt(1U).GetPointer<uint32_t>() = 0U;
                    return ge::GRAPH_SUCCESS;
                  },
                  {}, {1U}),
              "CheckOutputShapesEmpty");
  const auto first_alloc = fixture.Add(2U, "first_allocation",
                                       MakeControlAction(
                                           [](ControlFrame &frame) {
                                             auto *events = frame.Events();
                                             frame.ChainAt(2U).Set(reinterpret_cast<void *>(events[4U]), nullptr);
                                             return ge::GRAPH_SUCCESS;
                                           },
                                           {}, {2U}),
                                       "AllocMemHbm");
  main.kernels[first_alloc].outputs = {{2U, Om2ValueType::kGertTensorDataPtr}};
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
}

uint32_t AddSecondConsecutiveIf(DispatchPipelineFixture &fixture, bool pure_second_if) {
  auto &main = fixture.program.main;
  fixture.Add(4U, "second_condition",
              DispatchProbeCall(1U, ProbeAction::kRootReady) + MakeControlAction(
                                                                   [](ControlFrame &frame) {
                                                                     *frame.ChainAt(3U).GetPointer<uint32_t>() = 0U;
                                                                     return ge::GRAPH_SUCCESS;
                                                                   },
                                                                   {}, {3U}),
              pure_second_if ? "CheckOutputShapesEmpty" : "SyncStream");
  fixture.Add(5U, "second_tiling", DispatchProbeCall(1U, ProbeAction::kBranchReady), "Tiling");
  const auto second_alloc =
      fixture.Add(5U, "second_allocation",
                  MakeControlAction(
                      [](ControlFrame &frame) {
                        auto *data = frame.ChainAt(2U).GetValue<gert::GertTensorData *>();
                        if (data == nullptr || data->GetGertMemBlock() != nullptr || data->GetAddr() == nullptr) {
                          return ge::GRAPH_FAILED;
                        }
                        return ge::GRAPH_SUCCESS;
                      },
                      {2U}, {}) +
                      DispatchProbeCall(1U, ProbeAction::kAllocateWithoutRelease) +
                      MakeControlAction(
                          [](ControlFrame &frame) {
                            *frame.ChainAt(4U).GetPointer<uint32_t>() = 1U;
                            return ge::GRAPH_SUCCESS;
                          },
                          {}, {4U}),
                  "AllocMemHbm");
  main.kernels[second_alloc].outputs = {{4U, Om2ValueType::kUInt32T}};
  fixture.AddLaunchFree(5U, DispatchProbeCall(1U, ProbeAction::kSecondLaunch),
                        MakeControlAction(
                            [](ControlFrame &frame) {
                              if (frame.ChainAt(4U).GetValue<uint32_t>() != 1U) {
                                return ge::GRAPH_FAILED;
                              }
                              return ge::GRAPH_SUCCESS;
                            },
                            {4U}, {}) +
                            DispatchProbeCall(1U, ProbeAction::kSecondWorkspaceFree));
  return second_alloc;
}

void BindSecondWorkspaceAction(DispatchPipelineFixture &fixture, uint32_t second_alloc, uint32_t workspace_free) {
  auto &program = fixture.program;
  auto &main = program.main;
  // All free inputs must originate in this branch, including test metadata.
  const auto local_events = static_cast<uint32_t>(program.chains.size());
  program.chains.push_back({local_events, ChainSourceKind::kKernelOutput});
  const auto local_action = static_cast<uint32_t>(program.chains.size());
  program.chains.push_back({local_action, ChainSourceKind::kKernelOutput});
  auto &free_action = fixture.actions.back();
  free_action.events_chain = local_events;
  free_action.token = local_action;
  const size_t free_action_index = fixture.actions.size() - 1U;
  for (auto &action : fixture.actions) {
    if (action.kernel == second_alloc) {
      action = std::move(action) + MakeControlAction(
                                       [local_events, local_action, free_action_index](ControlFrame &frame) {
                                         frame.ChainAt(local_events).Set(frame.Events(), nullptr);
                                         *frame.ChainAt(local_action).GetPointer<size_t>() = free_action_index;
                                         return ge::GRAPH_SUCCESS;
                                       },
                                       {}, {local_events, local_action});
      break;
    }
  }
  main.kernels[workspace_free].inputs = {{4U, Om2ValueType::kUInt32T}};
  main.kernel_dependencies.push_back({second_alloc, workspace_free});
}

DispatchPipelineFixture ConsecutiveIfProgram(bool pure_second_if) {
  DispatchPipelineFixture fixture;
  auto &program = fixture.program;
  auto &main = program.main;
  main.regions.resize(7U);
  program.chains.push_back(program.chains[3U]);
  program.chains.back().index = 4U;
  AddFirstConsecutiveIf(fixture);

  const auto second_alloc = AddSecondConsecutiveIf(fixture, pure_second_if);
  const auto workspace_free = main.regions[5U].steps.back().kernel_index;
  BindSecondWorkspaceAction(fixture, second_alloc, workspace_free);
  main.regions[0U].steps.push_back(control_flow_fixture::IfStep(3U, 4U, 5U, 6U));
  main.regions[0U].step_control_dependencies = {{0U, 1U}, {0U, 2U}};
  return fixture;
}

void CheckConsecutiveIfSchedule(const ::om2::multithread::MultiThreadSchedule &schedule) {
  for (const auto expected :
       {::om2::multithread::ScheduleRow{::om2::multithread::ScheduleOp::kRunKernel, 3U, 0U, 1U},
        ::om2::multithread::ScheduleRow{::om2::multithread::ScheduleOp::kRunBranchDispatch, 0U, 0U, 3U},
        ::om2::multithread::ScheduleRow{::om2::multithread::ScheduleOp::kRunKernel, 9U, 0U, 0U}}) {
    EXPECT_TRUE(std::any_of(schedule.rows.begin(), schedule.rows.end(), [expected](const auto &row) {
      return row.op == expected.op && row.a == expected.a && row.b == expected.b && row.c == expected.c;
    }));
  }
}

TEST_F(ControlFlowCodegenUT, ExplicitDeviceOrderPreservesProtectedCrossIfExecutionAndOomRecovery) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  GertRuntimeStub stub(std::make_unique<RuntimeStubImpl>(), true, nullptr);
  BranchDispatchProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ProgramBodyCodegenResult generated;
  auto fixture = ConsecutiveIfProgram(true);
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(fixture, 3U, runner, probe, generated));
  std::string generated_source;
  for (const auto &artifact : generated.artifacts) {
    generated_source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  // Both the branch-local and the parent Free may make OOM recovery observe LAUNCH progress.
  ::om2::multithread::MultiThreadSchedule schedule;
  ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(fixture.program, 3U, schedule));
  CheckConsecutiveIfSchedule(schedule);
  for (const bool oom : {false, true}) {
    SCOPED_TRACE(oom);
    probe.Reset(oom, false, false);
    ParentFreeMemBlock block;
    GertTensorData tensor(64U, kOnDeviceHbm, 0, &block);
    probe.events[4U] = reinterpret_cast<uintptr_t>(&tensor);
    auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.launch_started));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(block.freed));
    EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.branch_ready));
    CheckUnsubmittedRecovery(probe, oom);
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
    EXPECT_TRUE(probe.branch_ready.load());
    EXPECT_TRUE(block.freed.load());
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
  auto fixture = ConsecutiveIfProgram(false);
  ASSERT_NO_FATAL_FAILURE(LoadDispatchPipeline(fixture, 3U, runner, probe, generated));
  probe.Reset(false, false, false);
  ParentFreeMemBlock block;
  GertTensorData tensor(64U, kOnDeviceHbm, 0, &block);
  probe.events[4U] = reinterpret_cast<uintptr_t>(&tensor);
  auto result = std::async(std::launch::async, [&] { return runner.Run(GertModelRunConfig{}); });
  EXPECT_TRUE(BranchDispatchProbe::WaitUntil(probe.launch_started));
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

ge::graphStatus SeedDirectCalc(KernelContext *context) {
  auto *events = context->GetInputValue<uint64_t *>(0U);
  if (events[5U] != 0U) {
    context->GetOutput(0U)->Set(nullptr, nullptr);
  } else {
    context->GetOutput(0U)->SetWithDefaultDeleter(new StorageShape({17}, {17}));
  }
  const auto dim = events[6U] != 0U ? std::numeric_limits<int64_t>::max() : 25;
  context->GetOutput(1U)->SetWithDefaultDeleter(new StorageShape({dim}, {dim}));
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveDirectCalc(KernelContext *context) {
  auto *events = context->GetInputValue<uint64_t *>(0U);
  events[7U] = context->GetInputValue<uint64_t>(1U) + context->GetInputValue<uint64_t>(2U);
  ++events[4U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SeedDirectCalc).RunFunc(SeedDirectCalc);
REGISTER_KERNEL(Om2ObserveDirectCalc).RunFunc(ObserveDirectCalc);

KernelProgramInfo DirectCalcKernel(uint32_t shape, uint32_t output) {
  ge::ExecuteGraph graph("direct_calc");
  const auto *node = graph.AddNode(std::make_shared<ge::OpDesc>("calc", "CalcUnalignedTensorSizeFromStorage"));
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("CalcUnalignedTensorSizeFromStorage");
  const std::vector<uint32_t> inputs{5U, shape}, outputs{output}, restored{0U};
  std::vector<Chain> values(2U);
  values[0U].GetValue<ge::DataType>() = ge::DT_FLOAT;
  KernelProgramInfo kernel;
  EXPECT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, values, restored), kernel),
            ge::GRAPH_SUCCESS);
  kernel.impl_type = builder->GetImplType();
  kernel.code_builder = std::move(builder);
  return kernel;
}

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
    kernel.inputs = {{0U}};
  }
  program.main.kernels[1].inputs.push_back({0U});
  program.main.kernels[2].execution_node_name = "skipped";
  program.main.kernels[2].kernel_type = "Om2NeverResolveEmpty";
  program.main.kernels[2].impl_type = KernelImplType::kEmptyImpl;
  program.chains.resize(6U);
  for (uint32_t i = 1U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  KernelProgramInfo seed;
  program_body_fixture::UseRegisteredKernel(seed, "Om2SeedDirectCalc", {{0U}}, {{1U}, {3U}});
  program.main.kernels.push_back(std::move(seed));
  program.main.kernels.push_back(DirectCalcKernel(1U, 2U));
  program.main.kernels.push_back(DirectCalcKernel(3U, 4U));
  KernelProgramInfo observer;
  program_body_fixture::UseRegisteredKernel(observer, "Om2ObserveDirectCalc", {{0U}, {2U}, {4U}});
  program.main.kernels.push_back(std::move(observer));
  using control_flow_fixture::KernelStep;
  program.main.regions[0].steps = {KernelStep(1U), KernelStep(2U), KernelStep(0U), KernelStep(3U),
                                   KernelStep(2U), KernelStep(4U), KernelStep(5U), KernelStep(6U)};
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
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
}

class SyncResultProbe final : public ge::AclRuntimeStub {
 public:
  SyncResultProbe() : previous_(ge::AclRuntimeStub::GetInstance()) {
    ge::AclRuntimeStub::Install(this);
  }
  ~SyncResultProbe() override {
    ge::AclRuntimeStub::Install(previous_);
  }
  aclError aclrtSynchronizeStreamWithTimeout(aclrtStream, int32_t) override {
    ++calls;
    return result;
  }
  aclError result = ACL_SUCCESS;
  size_t calls = 0U;

 private:
  ge::AclRuntimeStub *previous_;
};

void ExpectDirectSuccessLayout(const std::array<uint64_t, 8U> &events, GertRuntimeStub &runtime_stub, bool trace) {
  EXPECT_EQ(events[2], 2U);
  EXPECT_EQ(events[4], 1U);  // One observer runs after the genuine Calc group.
  EXPECT_EQ(events[7], 168U);
  EXPECT_NE(events[0], 0U);
  EXPECT_EQ(events[0] % alignof(std::max_align_t), 0U);
  const auto stride = sizeof(KernelContext) + 2U * sizeof(AsyncAnyValue *) + sizeof(KernelExtendInfo);
  const auto alignment = alignof(std::max_align_t);
  EXPECT_EQ(events[1], events[0] + (stride + alignment - 1U) / alignment * alignment);
  const auto logs = runtime_stub.GetSlogStub().GetLogs(DLOG_DEBUG);
  const auto count = [&](const std::string &prefix) {
    return std::count_if(logs.begin(), logs.end(), [&](const auto &log) {
      return log.content.find(prefix) != std::string::npos &&
             log.content.find("[phase=1][index=1][type=Om2DirectContextProbe][context_first]") != std::string::npos;
    });
  };
  EXPECT_EQ(count("[KernelTrace][Begin]"), trace ? 1 : 0);
  EXPECT_EQ(count("[KernelTrace][End]"), trace ? 1 : 0);
}

void CheckDirectSuccessfulRun(std::array<uint64_t, 8U> &events, ge::om2_test::GeneratedModelRunner &runner,
                              GertRuntimeStub &runtime, GertModelRunConfig &run, const int level) {
  events.fill(0U);
  runtime.GetSlogStub().Clear();
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  ExpectDirectSuccessLayout(events, runtime, level == DLOG_DEBUG && runtime.GetSlogStub().GetLevel() == DLOG_DEBUG);
}

void CheckDirectFailuresAndRecovery(std::array<uint64_t, 8U> &events, ge::om2_test::GeneratedModelRunner &runner,
                                    GertRuntimeStub &runtime, GertModelRunConfig &run, SyncResultProbe &sync,
                                    const int level) {
  runtime.GetSlogStub().SetLevel(level);
  ExpectDirectFailure(events, runner, run, 3U, 1U, ACL_ERROR_FAILURE, 1U);
  ExpectDirectFailure(events, runner, run, 5U, 1U, ACL_ERROR_FAILURE, 0x40000000U);
  ExpectDirectFailure(events, runner, run, 6U, 1U, ACL_ERROR_FAILURE, 0x40000000U);
  sync.result = 456731;
  const auto sync_calls = sync.calls;
  ASSERT_EQ(runner.Run(run), 456731);
  EXPECT_EQ(sync.calls, sync_calls + 1U);
  EXPECT_EQ(events[7], 168U);
  ExpectDirectFailure(events, runner, run, 6U, 1U, ACL_ERROR_FAILURE, 0x40000000U);
  sync.result = ACL_SUCCESS;
  ASSERT_NO_FATAL_FAILURE(CheckDirectSuccessfulRun(events, runner, runtime, run, level));
}

TEST_F(ControlFlowCodegenUT, DirectSequentialStepsPreserveErrorsTraceAndContextLayout) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  auto program = BranchProgram(false);
  PrepareDirectSequentialProgram(program);
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDirectSequentialProgram(program, so));

  GertRuntimeStub runtime_stub;
  const auto *funcs = KernelRegistry::GetInstance().FindKernelFuncs("CalcUnalignedTensorSizeFromStorage");
  ASSERT_NE(funcs, nullptr);
  auto calc_funcs = *funcs;
  calc_funcs.trace_printer = [](const KernelContext *) -> std::vector<std::string> {
    ADD_FAILURE() << "Built-in Exec_* must not invoke the registered trace printer";
    return {};
  };
  runtime_stub.GetKernelStub().SetUp("CalcUnalignedTensorSizeFromStorage", calc_funcs);
  SyncResultProbe sync;
  for (const int level : {DLOG_ERROR, DLOG_DEBUG}) {
    runtime_stub.GetSlogStub().SetLevel(level);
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
      for (const int run_level : {DLOG_ERROR, DLOG_DEBUG, DLOG_ERROR}) {
        runtime_stub.GetSlogStub().SetLevel(run_level);
        ASSERT_NO_FATAL_FAILURE(CheckDirectSuccessfulRun(events, runner, runtime_stub, run, level));
      }
      ASSERT_NO_FATAL_FAILURE(CheckDirectFailuresAndRecovery(events, runner, runtime_stub, run, sync, level));
      ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
    }
  }
}

struct KernelTraceProbe {
  size_t runs = 0U;
  size_t printers = 0U;
  bool fail = false;
  bool valid_context = true;
  std::thread::id caller = std::this_thread::get_id();
  bool ran_on_worker = false;
};
thread_local const KernelContext *last_trace_context = nullptr;

ge::graphStatus RunKernelTraceProbe(KernelContext *context) {
  auto *probe = context->GetInputValue<KernelTraceProbe *>(0U);
  ++probe->runs;
  probe->ran_on_worker = probe->ran_on_worker || (std::this_thread::get_id() != probe->caller);
  last_trace_context = context;
  return probe->fail ? ge::GRAPH_PARAM_INVALID : ge::GRAPH_SUCCESS;
}

std::string KernelTraceHexPayload() {
  std::string payload;
  for (size_t byte = 0U; byte < 200U; ++byte) {
    payload += "0xab ";
  }
  return payload;
}

struct KernelTraceNameCase {
  std::string name;
  std::string payload;
  bool include_node_name;
};

const std::vector<KernelTraceNameCase> &KernelTraceNameCases() {
  static const std::vector<KernelTraceNameCase> cases{
      {std::string(256U, 'b'), "boundary_256_payload: " + std::string(2000U, 'b') + "tail", true},
      {std::string(257U, 'c'), "boundary_257_payload: " + std::string(2000U, 'c') + "tail", false},
      {"op[0]", "bracket_pair_payload: " + std::string(2000U, 'd') + "tail", false},
      {"op]x", "closing_bracket_payload: " + std::string(2000U, 'e') + "tail", false},
      {"op[a", "opening_bracket_payload: " + std::string(2000U, 'f') + "tail", true}};
  return cases;
}

std::vector<std::string> PrintKernelTraceProbe(const KernelContext *context) {
  auto *probe = context->GetInputValue<KernelTraceProbe *>(0U);
  ++probe->printers;
  probe->valid_context = probe->valid_context && (last_trace_context == context);
  const auto *info = static_cast<const KernelExtendInfo *>(context->GetContext()->kernel_extend_info);
  const std::string name = info->GetKernelName();
  if (name == "trace_empty") {
    return {};
  }
  for (const auto &test_case : KernelTraceNameCases()) {
    if (name == test_case.name) {
      return {test_case.payload};
    }
  }
  if (name.size() > 1024U) {
    return {"long node detail", std::string(5000U, 'y') + "tail"};
  }
  return {"Tiling cache status: hit\nsecond line",
          "Tiling address offset 64, Tiling data(200 bytes): " + KernelTraceHexPayload(), "",
          std::string(5000U, 'x') + "tail"};
}
REGISTER_KERNEL(Om2KernelTraceProbe).RunFunc(RunKernelTraceProbe).TracePrinter(PrintKernelTraceProbe);
REGISTER_KERNEL(Om2KernelTraceAbsent).RunFunc(RunKernelTraceProbe);

void CompileKernelTraceProgram(GertModelDataFile &so) {
  ProgramInfo program;
  control_flow_fixture::InitializeBranchResources(program);
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  std::vector<std::string> names{"trace_details", "trace_empty", "trace_absent", std::string(1200U, 'n')};
  for (const auto &test_case : KernelTraceNameCases()) {
    names.push_back(test_case.name);
  }
  for (uint32_t i = 0U; i < names.size(); ++i) {
    KernelProgramInfo kernel;
    program_body_fixture::UseRegisteredKernel(kernel, i == 2U ? "Om2KernelTraceAbsent" : "Om2KernelTraceProbe", {{0U}});
    kernel.execution_node_name = names[i];
    program.main.kernels.push_back(std::move(kernel));
    program.main.regions[0].steps.push_back(control_flow_fixture::KernelStep(i));
    if (i > 0U) {
      program.main.kernel_dependencies.push_back({i - 1U, i});
    }
  }
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "kernel_trace_registered";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, generated), ge::SUCCESS);
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
}

void ExpectSegmentedTraceMessage(GertRuntimeStub &runtime, const std::string &prefix, const std::string &message) {
  const std::string header = "OM2 TraceKernelDetails: " + prefix;
  std::string reconstructed;
  size_t chunks = 0U;
  for (const auto &log : runtime.GetSlogStub().GetLogs(DLOG_INFO)) {
    const auto pos = log.content.find(header);
    if (pos != std::string::npos) {
      const auto chunk = log.content.substr(pos + header.size());
      if (reconstructed.empty() && (chunk.find(message.substr(0U, 16U)) != 0U)) {
        continue;
      }
      EXPECT_EQ(log.content.find("[OM2]"), std::string::npos);
      EXPECT_EQ(log.content.find("[OM2] RunKernel:"), std::string::npos);
      reconstructed += chunk;
      EXPECT_LT(log.content.size(), 1024U);
      ++chunks;
      if (reconstructed.size() >= message.size()) {
        break;
      }
    }
  }
  EXPECT_GT(chunks, 1U);
  EXPECT_EQ(reconstructed, message);
}

void ExpectTraceTilingBytes(GertRuntimeStub &runtime) {
  const std::string header = "Tiling address offset 64, Tiling data(200 bytes): ";
  const auto expected = header + KernelTraceHexPayload();
  std::string reconstructed;
  size_t chunks = 0U;
  for (const auto &log : runtime.GetSlogStub().GetLogs(DLOG_INFO)) {
    if (log.content.find("OM2 TraceKernelDetails: [KernelTrace][trace_details]") == std::string::npos) {
      continue;
    }
    size_t column = 0U;
    // slog adds [INFO]; file:line, KernelTrace and node supply the other three closing brackets.
    for (size_t field = 0U; field < 4U; ++field) {
      const auto bracket = log.content.find(']', column);
      ASSERT_NE(bracket, std::string::npos);
      column = bracket + 1U;
    }
    const auto payload = log.content.substr(column);
    if (reconstructed.empty() && (payload.find(header) != 0U)) {
      continue;
    }
    reconstructed += payload;
    ++chunks;
    if (reconstructed.size() >= expected.size()) {
      break;
    }
  }
  ASSERT_EQ(reconstructed, expected);
  EXPECT_GT(chunks, 1U);
  size_t bytes = 0U;
  for (size_t offset = header.size(); offset < reconstructed.size(); offset += 5U) {
    EXPECT_EQ(reconstructed.substr(offset, 5U), "0xab ");
    ++bytes;
  }
  EXPECT_EQ(bytes, 200U);
}

void ExpectKernelTraceDetails(GertRuntimeStub &runtime) {
  const auto logs = runtime.GetSlogStub().GetLogs(DLOG_INFO);
  const auto count = [&](const std::string &text) {
    return std::count_if(logs.begin(), logs.end(),
                         [&](const auto &log) { return log.content.find(text) != std::string::npos; });
  };
  for (const auto *name : {"trace_details", "trace_empty", "trace_absent"}) {
    EXPECT_EQ(count(std::string("[OM2] RunKernel: [KernelTrace][") + name + "]"), 1);
  }
  const std::string detail = "OM2 TraceKernelDetails: [KernelTrace][trace_details]";
  EXPECT_EQ(count(detail + "Tiling cache status: hit"), 1);
  EXPECT_EQ(count(detail + "second line"), 1);
  ASSERT_NO_FATAL_FAILURE(ExpectTraceTilingBytes(runtime));
  EXPECT_EQ(count("OM2 TraceKernelDetails: [KernelTrace][trace_empty]"), 0);
  EXPECT_EQ(count("OM2 TraceKernelDetails: [KernelTrace][trace_absent]"), 0);
  EXPECT_EQ(count("[OM2] TraceKernelDetails:"), 0);
  EXPECT_EQ(count("[KernelTrace][Detail]"), 0);
  EXPECT_EQ(count("[OM2] RunKernel: [KernelTrace][" + std::string(1200U, 'n') + "]"), 1);
  EXPECT_EQ(count("[KernelTrace][" + std::string(256U, 'n') + "]"), 0);
  EXPECT_EQ(count("OM2 TraceKernelDetails: long node detail"), 1);
  EXPECT_EQ(count("[KernelTraceDetail]"), 0);
  ExpectSegmentedTraceMessage(runtime, "[KernelTrace][trace_details]", std::string(5000U, 'x') + "tail");
  ExpectSegmentedTraceMessage(runtime, "", std::string(5000U, 'y') + "tail");
  for (const auto &test_case : KernelTraceNameCases()) {
    EXPECT_EQ(count("[OM2] RunKernel: [KernelTrace][" + test_case.name + "]"), 1);
    const std::string prefix = test_case.include_node_name ? "[KernelTrace][" + test_case.name + "]" : "";
    EXPECT_EQ(count("OM2 TraceKernelDetails: " + prefix + test_case.payload.substr(0U, 16U)), 1);
    if (!test_case.include_node_name) {
      EXPECT_EQ(count("OM2 TraceKernelDetails: [KernelTrace][" + test_case.name.substr(0U, 256U)), 0);
    }
    ExpectSegmentedTraceMessage(runtime, prefix, test_case.payload);
  }
}

void RunFrozenKernelTrace(ge::om2_test::GeneratedModelRunner &runner, GertRuntimeStub &runtime, KernelTraceProbe &probe,
                          size_t workers, bool enabled) {
  GertModelRunConfig run;
  for (const int level : {DLOG_DEBUG, DLOG_ERROR, DLOG_INFO}) {
    runtime.GetSlogStub().SetLevel(level);
    runtime.GetSlogStub().Clear();
    probe = {};
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_EQ(probe.runs, 4U + KernelTraceNameCases().size());
    EXPECT_EQ(probe.ran_on_worker, workers > 1U);
    EXPECT_EQ(probe.printers, enabled ? 3U + KernelTraceNameCases().size() : 0U);
    EXPECT_TRUE(probe.valid_context);
    if (enabled && level <= DLOG_INFO) {
      ASSERT_NO_FATAL_FAILURE(ExpectKernelTraceDetails(runtime));
    } else {
      EXPECT_EQ(runtime.GetSlogStub().FindLog(DLOG_INFO, "OM2 TraceKernelDetails:"), -1);
      EXPECT_EQ(runtime.GetSlogStub().FindLog(DLOG_INFO, "[OM2] RunKernel: [KernelTrace]"), -1);
    }
  }
}

void CheckKernelTraceInstance(ge::om2_test::GeneratedModelRunner &runner, GertRuntimeStub &runtime, size_t workers,
                              int load_level) {
  const ge::om2_test::ScopedEnvVar requested("MAX_RUNTIME_CORE_NUMBER", std::to_string(workers).c_str());
  runtime.GetSlogStub().SetLevel(load_level);
  KernelTraceProbe probe;
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &probe;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  ASSERT_NO_FATAL_FAILURE(RunFrozenKernelTrace(runner, runtime, probe, workers, load_level == DLOG_DEBUG));
  probe = {};
  probe.fail = true;
  runtime.GetSlogStub().Clear();
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_ERROR_FAILURE);
  EXPECT_EQ(probe.runs, 1U);
  EXPECT_EQ(probe.printers, 0U);
  EXPECT_EQ(runtime.GetSlogStub().FindLog(DLOG_INFO, "[KernelTrace][trace_details]"), -1);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(ControlFlowCodegenUT, RegisteredKernelTracePrintsDetailsInSerialAndWorkerThreads) {
  // slow_test_limit = 20000
  // One dual-view SO; Load selects workers and freezes the DEBUG execution template.
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileKernelTraceProgram(so));
  GertRuntimeStub runtime;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  for (const size_t workers : {1U, 3U}) {
    for (const int load_level : {DLOG_INFO, DLOG_DEBUG, DLOG_ERROR}) {
      SCOPED_TRACE(std::to_string(workers) + "/" + std::to_string(load_level));
      ASSERT_NO_FATAL_FAILURE(CheckKernelTraceInstance(runner, runtime, workers, load_level));
    }
  }
}

ge::graphStatus SeedBoundedPoints(KernelContext *context) {
  const auto *events = context->GetInputValue<uint64_t *>(0U);
  context->GetOutput(0U)->Set(reinterpret_cast<void *>(events[4U]), nullptr);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveBoundedPoints(KernelContext *context) {
  auto *events = context->GetInputValue<uint64_t *>(0U);
  for (size_t i = 1U; i < context->GetInputNum(); ++i) {
    if (reinterpret_cast<uintptr_t>(context->GetInputValue<void *>(i)) != events[4U]) {
      return ge::GRAPH_FAILED;
    }
  }
  events[7U] += context->GetInputNum() - 1U;
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SeedBoundedPoints).RunFunc(SeedBoundedPoints);
REGISTER_KERNEL(Om2ObserveBoundedPoints).RunFunc(ObserveBoundedPoints);

ProgramInfo BoundedPointProgram() {
  auto program = BranchProgram(false);
  program.init = {};
  program.deinit = {};
  program.main = {};
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  program.chains.resize(37U);
  for (uint32_t i = 1U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  const auto append = [&program](KernelProgramInfo kernel) {
    program.main.regions[0].steps.push_back(
        control_flow_fixture::KernelStep(static_cast<uint32_t>(program.main.kernels.size())));
    program.main.kernels.push_back(std::move(kernel));
  };
  KernelProgramInfo seed;
  program_body_fixture::UseRegisteredKernel(seed, "Om2SeedBoundedPoints", {{0U}}, {{1U}});
  append(std::move(seed));
  for (uint32_t i = 0U; i < 35U; ++i) {
    auto point = program_body_fixture::PointKernel({1U}, {i + 2U});
    point.execution_node_name = "independent_" + std::to_string(i);
    append(std::move(point));
  }
  KernelProgramInfo observer;
  std::vector<KernelPortInfo> inputs{{0U}};
  for (uint32_t i = 2U; i < 37U; ++i) {
    inputs.push_back({i});
  }
  program_body_fixture::UseRegisteredKernel(observer, "Om2ObserveBoundedPoints", std::move(inputs));
  append(std::move(observer));
  return program;
}

TEST_F(ControlFlowCodegenUT, BoundedUnconnectedFusionExecutesEveryMemberAcrossRuns) {
  // slow_test_limit = 10000
  // Compiles generated model SOs as part of this test.
  auto program = BoundedPointProgram();
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O2 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  ProgramBodyCodegenOption option;
  option.model_name = "bounded_fusion";
  option.source_file_name = "bounded_fusion.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  std::string source;
  for (const auto &artifact : generated.artifacts) {
    source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  EXPECT_NE(source.find("std::array<DirectImplDef, 3U>"), std::string::npos);
  EXPECT_NE(source.find("main_fused_r0_s1"), std::string::npos);
  EXPECT_NE(source.find("main_fused_r0_s17"), std::string::npos);
  EXPECT_NE(source.find("main_fused_r0_s33"), std::string::npos);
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
    events[4U] = i;
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_EQ(events[7], 35U * i);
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
