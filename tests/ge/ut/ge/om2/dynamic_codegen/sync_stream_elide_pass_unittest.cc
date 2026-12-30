/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <array>
#include <utility>

#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "common/om2/dynamic_codegen/pass/sync_stream_elide_pass.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/critical_section_config.h"
#include "program_body_codegen_fixture.h"
#include "register/kernel_registry.h"
#include "depends/slog/src/slog_stub.h"

static_assert(_GLIBCXX_USE_CXX11_ABI == 0, "These layout checks require the real ABI0 target");
static_assert(sizeof(gert::om2::ProgramOptimizeOption) == 8U, "Optimizer option ABI0 layout");
static_assert(sizeof(gert::om2::ProgramOptimizer) == 32U, "Optimizer ABI0 layout");
static_assert(offsetof(gert::om2::ProgramOptimizer, passes_) == 8U, "Optimizer pass vector offset");

namespace gert {
namespace om2 {
namespace {
class ScopedSyncLogLevel {
 public:
  ScopedSyncLogLevel() : slog_(ge::SlogStub::GetInstance()), previous_(slog_->GetLevel()) {
    slog_->SetLevel(DLOG_ERROR);
  }
  ~ScopedSyncLogLevel() {
    slog_->SetLevel(previous_);
  }

 private:
  ge::SlogStub *slog_;
  int previous_;
};

constexpr uint32_t kStream0 = 2U;
constexpr uint32_t kStream1 = 3U;
constexpr uint32_t kStreamBinding = 1U;

ge::graphStatus RunTaggedLaunch(KernelContext *) {
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SyncElideTestLaunch).RunFunc(RunTaggedLaunch).ConcurrentCriticalSectionKey(kKernelLaunch);
REGISTER_KERNEL(Om2SyncElideTestCustom).RunFunc([](KernelContext *) { return ge::GRAPH_SUCCESS; });

KernelPortInfo StreamPort(const uint32_t chain) {
  return {chain, Om2ValueType::kRtStreamTPtr};
}

ProgramStep KernelStep(const uint32_t index) {
  ProgramStep step;
  step.kernel_index = index;
  return step;
}

uint32_t AddKernel(ProgramBlock &block, const char *type, std::vector<KernelPortInfo> inputs = {},
                   std::vector<KernelPortInfo> outputs = {}, const size_t region = 0U) {
  const auto index = static_cast<uint32_t>(block.kernels.size());
  KernelProgramInfo kernel;
  kernel.execution_node_name = type + std::to_string(index);
  kernel.kernel_type = type;
  kernel.inputs = std::move(inputs);
  kernel.outputs = std::move(outputs);
  block.kernels.push_back(std::move(kernel));
  block.regions[region].steps.push_back(KernelStep(index));
  return index;
}

uint32_t AddSync(ProgramBlock &block, const uint32_t stream = kStream0, const size_t region = 0U) {
  return AddKernel(block, "SyncStream", {StreamPort(stream)}, {}, region);
}

class SyncProgram {
 public:
  SyncProgram() {
    program.main.root_region_index = 0U;
    program.main.regions.resize(1U);
    program.chains.resize(4U);
    for (uint32_t i = 0U; i < program.chains.size(); ++i) {
      program.chains[i].index = i;
    }
    program.chains[kStreamBinding].source_kind = ChainSourceKind::kRuntimeBinding;
    program.chains[kStreamBinding].binding_kind = ChainBindingKind::kStream;
    program.chains[kStreamBinding].binding_phase = ChainBindingPhase::kLoad;
    program.chains[kStreamBinding].source_index = 0;
  }

  void Optimize(const bool expected_changed, const size_t threads = 1U) {
    bool changed = !expected_changed;
    ASSERT_EQ(SyncStreamElidePass().Run(program,
                                        ProgramOptimizeOption{threads > 1U ? ProgramOptimizeMode::kMultithread
                                                                           : ProgramOptimizeMode::kSerial},
                                        changed),
              ge::SUCCESS);
    EXPECT_EQ(changed, expected_changed);
  }

  void ExpectElided(const uint32_t kernel_index, const bool expected) const {
    EXPECT_EQ(program.main.kernels[kernel_index].impl_type == KernelImplType::kEmptyImpl, expected);
  }

  ProgramInfo program;
};

TEST(SyncStreamElidePassUT, ElidesConsecutiveSameStreamAndIsIdempotent) {
  SyncProgram fixture;
  auto &main = fixture.program.main;
  const auto first = AddSync(main);
  const auto duplicate = AddSync(main);
  const auto third = AddSync(main);
  auto &kernel = main.kernels[duplicate];
  kernel.code_builder = CreateFreeMemoryCodeBuilder(0U);
  main.kernel_dependencies = {{first, duplicate}, {duplicate, third}};
  main.regions[0U].step_control_dependencies = {{0U, 1U}, {1U, 2U}};
  fixture.program.init.regions.resize(1U);
  fixture.program.deinit.regions.resize(1U);
  for (auto *block : {&fixture.program.init, &fixture.program.deinit}) {
    AddSync(*block);
    AddSync(*block);
  }

  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(true));
  fixture.ExpectElided(first, false);
  fixture.ExpectElided(duplicate, true);
  fixture.ExpectElided(third, true);
  EXPECT_EQ(kernel.code_builder, nullptr);
  ASSERT_EQ(main.regions[0U].steps.size(), 3U);
  EXPECT_EQ(main.regions[0U].steps[1U].kernel_index, duplicate);
  ASSERT_EQ(main.kernel_dependencies.size(), 2U);
  EXPECT_EQ(main.kernel_dependencies[1U].predecessor, duplicate);
  EXPECT_EQ(main.kernel_dependencies[1U].successor, third);
  ASSERT_EQ(main.regions[0U].step_control_dependencies.size(), 2U);
  EXPECT_EQ(main.regions[0U].step_control_dependencies[1U].predecessor_step, 1U);
  EXPECT_EQ(main.regions[0U].step_control_dependencies[1U].successor_step, 2U);
  for (const auto *block : {&fixture.program.init, &fixture.program.deinit}) {
    EXPECT_EQ(block->kernels[1U].impl_type, KernelImplType::kRunFuncImpl);
  }
  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
}

TEST(SyncStreamElidePassUT, RegisteredKernelsWithNoStreamDataflowAllowElision) {
  for (const auto *type :
       {"FreeMemory", "CopyD2H", "BuildTensor", "InferShape", "CacheableTiling", "CalcTensorSizeFromShape"}) {
    SCOPED_TRACE(type);
    ASSERT_NE(KernelRegistry::GetInstance().FindKernelInfo(type), nullptr);
    SyncProgram fixture;
    auto &main = fixture.program.main;
    AddSync(main);
    AddKernel(main, type, {{0U, Om2ValueType::kUInt64T}});
    const auto duplicate = AddSync(main);
    ASSERT_NO_FATAL_FAILURE(fixture.Optimize(true));
    fixture.ExpectElided(duplicate, true);
  }
}

TEST(SyncStreamElidePassUT, LaunchAndStreamTouchingKernelsRetainSync) {
  for (const auto *type : {"LaunchKernelV2", "UpdateExtShape", "EnsureTensorAtOutMemory"}) {
    SCOPED_TRACE(type);
    ASSERT_NE(KernelRegistry::GetInstance().FindKernelInfo(type), nullptr);
    SyncProgram fixture;
    auto &main = fixture.program.main;
    AddSync(main);
    AddKernel(main, type, {StreamPort(kStream0)});
    const auto after = AddSync(main);
    ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
    fixture.ExpectElided(after, false);
  }
}

TEST(SyncStreamElidePassUT, DeviceAndSubgraphBarriersRetainSyncWithoutStreamInputs) {
  const auto *custom = KernelRegistry::GetInstance().FindKernelInfo("Om2SyncElideTestLaunch");
  ASSERT_NE(custom, nullptr);
  ASSERT_EQ(custom->critical_section, kKernelLaunch);
  for (const auto *type : {"DavinciModelExecute", "SubgraphCall", "Om2SyncElideTestLaunch"}) {
    SCOPED_TRACE(type);
    SyncProgram fixture;
    auto &main = fixture.program.main;
    AddSync(main);
    AddSync(main, kStream1);
    AddKernel(main, type);
    const auto after0 = AddSync(main);
    const auto after1 = AddSync(main, kStream1);
    ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
    fixture.ExpectElided(after0, false);
    fixture.ExpectElided(after1, false);
  }
}

TEST(SyncStreamElidePassUT, UnknownRunFunctionAndInvalidSyncResetKnowledge) {
  constexpr auto *unknown = "Om2SyncElideUnregisteredTestKernel";
  ASSERT_EQ(KernelRegistry::GetInstance().FindKernelInfo(unknown), nullptr);
  SyncProgram fixture;
  auto &main = fixture.program.main;
  AddSync(main);
  AddKernel(main, unknown);
  const auto after_unknown = AddSync(main);
  const auto missing_input = AddKernel(main, "SyncStream");
  const auto after_missing = AddSync(main);
  const auto extra_output = AddKernel(main, "SyncStream", {StreamPort(kStream0)}, {StreamPort(0U)});
  const auto after_output = AddSync(main);
  const auto bad_chain = AddSync(main, kInvalidProgramIndex);
  const auto after_invalid = AddSync(main);
  const auto generated = AddSync(main);
  main.kernels[generated].impl_type = KernelImplType::kCodegenImpl;
  const auto after_generated = AddSync(main);
  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
  for (const auto index : {after_unknown, missing_input, after_missing, extra_output, after_output, bad_chain,
                           after_invalid, generated, after_generated}) {
    fixture.ExpectElided(index, false);
  }
}

TEST(SyncStreamElidePassUT, RootStreamBindingAccessInvalidatesAllStreams) {
  for (const bool writes_binding : {false, true}) {
    SCOPED_TRACE(writes_binding);
    SyncProgram fixture;
    auto &main = fixture.program.main;
    AddSync(main);
    AddSync(main, kStream1);
    AddKernel(main, "BuildTensor",
              writes_binding ? std::vector<KernelPortInfo>{} : std::vector<KernelPortInfo>{StreamPort(kStreamBinding)},
              writes_binding ? std::vector<KernelPortInfo>{StreamPort(kStreamBinding)} : std::vector<KernelPortInfo>{});
    const auto after0 = AddSync(main);
    const auto after1 = AddSync(main, kStream1);
    ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
    fixture.ExpectElided(after0, false);
    fixture.ExpectElided(after1, false);
  }
}

TEST(SyncStreamElidePassUT, TracksEachStreamUntilAStreamChainIsOverwritten) {
  SyncProgram fixture;
  auto &main = fixture.program.main;
  const auto first0 = AddSync(main);
  const auto first1 = AddSync(main, kStream1);
  const auto duplicate0 = AddSync(main);
  AddKernel(main, "BuildTensor", {}, {StreamPort(kStream0)});
  const auto overwritten0 = AddSync(main);
  const auto after_overwrite1 = AddSync(main, kStream1);
  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(true));
  fixture.ExpectElided(first0, false);
  fixture.ExpectElided(first1, false);
  fixture.ExpectElided(duplicate0, true);
  fixture.ExpectElided(overwritten0, false);
  fixture.ExpectElided(after_overwrite1, false);
}

TEST(SyncStreamElidePassUT, PropagatesUntypedStreamAliasesFromInitIntoMain) {
  ASSERT_NE(KernelRegistry::GetInstance().FindKernelInfo("IncreaseStepId"), nullptr);
  SyncProgram fixture;
  auto &init = fixture.program.init;
  init.regions.resize(1U);
  const KernelPortInfo untyped_alias{kStream1};
  AddKernel(init, "PointFromInputs", {{kStream0}}, {untyped_alias});
  auto &main = fixture.program.main;
  AddSync(main);
  AddKernel(main, "IncreaseStepId", {untyped_alias});
  const auto after_alias_use = AddSync(main);
  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
  fixture.ExpectElided(after_alias_use, false);
}

TEST(SyncStreamElidePassUT, StreamAccessInvalidatesSyncForOtherPotentialAliases) {
  ASSERT_NE(KernelRegistry::GetInstance().FindKernelInfo("EnsureTensorAtOutMemory"), nullptr);
  SyncProgram fixture;
  auto &main = fixture.program.main;
  AddSync(main);
  AddSync(main, kStream1);
  AddKernel(main, "EnsureTensorAtOutMemory", {StreamPort(kStream1)});
  const auto after_alias_use = AddSync(main);
  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
  fixture.ExpectElided(after_alias_use, false);
}

TEST(SyncStreamElidePassUT, DiscoversMultiHopInitAliasesFromUntypedSyncAndTypedOutputs) {
  ASSERT_NE(KernelRegistry::GetInstance().FindKernelInfo("IncreaseStepId"), nullptr);
  for (const auto seed_type :
       {Om2ValueType::kUnknown, Om2ValueType::kRtStreamTPtr, Om2ValueType::kTypedContinuousVectorRtStreamTPtr}) {
    SCOPED_TRACE(static_cast<int>(seed_type));
    SyncProgram fixture;
    constexpr uint32_t kSecondAlias = 4U;
    constexpr uint32_t kTypedSeed = 5U;
    for (const auto index : {kSecondAlias, kTypedSeed}) {
      fixture.program.chains.push_back({index, ChainSourceKind::kKernelOutput});
    }
    auto &init = fixture.program.init;
    init.regions.resize(1U);
    const KernelPortInfo first_alias{kStream1};
    const KernelPortInfo second_alias{kSecondAlias};
    const auto reverse = AddKernel(init, "IdentityAddr", {first_alias}, {second_alias});
    const auto seed = seed_type == Om2ValueType::kUnknown ? kStream0 : kTypedSeed;
    if (seed_type != Om2ValueType::kUnknown) {
      AddKernel(init, "Om2TypedStreamOutput", {}, {{seed, seed_type}});
    }
    AddKernel(init, "PointFromInputs", {{seed}}, {first_alias});
    auto &init_steps = init.regions[0U].steps;
    // Step order is topological, but kernel definitions present the second alias first.
    init_steps.erase(init_steps.begin());
    init_steps.push_back(KernelStep(reverse));

    auto &main = fixture.program.main;
    const auto first_sync = AddKernel(main, "SyncStream", {{kStream0}});
    AddKernel(main, "IncreaseStepId", {second_alias});
    const auto after_alias_use = AddKernel(main, "SyncStream", {{kStream0}});
    ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
    fixture.ExpectElided(first_sync, false);
    fixture.ExpectElided(after_alias_use, false);
  }
}

TEST(SyncStreamElidePassUT, ControlFlowClearsRootKnowledgeAndKeepsEachRegionIndependent) {
  for (const auto kind : {ProgramStepKind::kIf, ProgramStepKind::kWhile}) {
    SCOPED_TRACE(static_cast<int>(kind));
    SyncProgram fixture;
    auto &main = fixture.program.main;
    main.regions.resize(3U);
    AddSync(main);
    ProgramStep control;
    control.kind = kind;
    control.condition_region_index = 1U;
    control.if_info.branches.resize(1U);
    control.if_info.branches[0U].region_index = 2U;
    control.while_info.condition_region_index = 1U;
    control.while_info.body_region_index = 2U;
    main.regions[0U].steps.push_back(control);
    const auto after = AddSync(main);
    const auto condition = AddSync(main, kStream0, 1U);
    const auto branch = AddSync(main, kStream0, 2U);
    const auto branch_duplicate = AddSync(main, kStream0, 2U);
    ASSERT_NO_FATAL_FAILURE(fixture.Optimize(true));
    fixture.ExpectElided(after, false);
    fixture.ExpectElided(condition, false);
    fixture.ExpectElided(branch, false);
    fixture.ExpectElided(branch_duplicate, true);
  }
}

TEST(SyncStreamElidePassUT, SkipsMultipleWorkers) {
  for (const size_t threads : {2U, 3U, 4U}) {
    SCOPED_TRACE(threads);
    SyncProgram fixture;
    auto &main = fixture.program.main;
    AddSync(main);
    const auto duplicate = AddSync(main);
    ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false, threads));
    fixture.ExpectElided(duplicate, false);
  }
}

TEST(SyncStreamElidePassUT, RetainsSyncReferencedFromAnotherRegion) {
  SyncProgram fixture;
  auto &main = fixture.program.main;
  main.regions.resize(2U);
  AddSync(main);
  const auto shared = AddSync(main);
  main.regions[1U].steps.push_back(KernelStep(shared));
  const auto local_duplicate = AddSync(main);
  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(true));
  fixture.ExpectElided(shared, false);
  fixture.ExpectElided(local_duplicate, true);
  ASSERT_EQ(main.regions[1U].steps.size(), 1U);
  EXPECT_EQ(main.regions[1U].steps.front().kernel_index, shared);
}

class RecordingPass final : public ProgramPass {
 public:
  RecordingPass(std::vector<uint64_t> &observed, const uint64_t next_value, const ge::Status result)
      : observed_(observed), next_value_(next_value), result_(result) {}

  const char *Name() const override {
    return "RecordingPass";
  }

  ge::Status Run(ProgramInfo &program, const ProgramOptimizeOption &option, bool &changed) override {
    EXPECT_EQ(option.mode, ProgramOptimizeMode::kMultithread);
    EXPECT_FALSE(changed);
    observed_.push_back(program.exec_const_hash);
    changed = program.exec_const_hash != next_value_;
    program.exec_const_hash = next_value_;
    return result_;
  }

 private:
  std::vector<uint64_t> &observed_;
  const uint64_t next_value_;
  const ge::Status result_;
};

TEST(ProgramOptimizerUT, RunsAddedPassesInOrderAndResetsChangedForEachPass) {
  std::vector<uint64_t> observed;
  ProgramOptimizer optimizer(ProgramOptimizeOption{ProgramOptimizeMode::kMultithread});
  optimizer.AddPass(std::make_unique<RecordingPass>(observed, 13U, ge::SUCCESS));
  optimizer.AddPass(std::make_unique<RecordingPass>(observed, 13U, ge::SUCCESS));
  optimizer.AddPass(std::make_unique<RecordingPass>(observed, 17U, ge::SUCCESS));
  ProgramInfo program;
  EXPECT_EQ(optimizer.Run(program), ge::SUCCESS);
  EXPECT_EQ(observed, (std::vector<uint64_t>{0U, 13U, 13U}));
  EXPECT_EQ(program.exec_const_hash, 17U);
}

TEST(ProgramOptimizerUT, ReturnsOriginalPassErrorAndStopsBeforeFollowingPass) {
  std::vector<uint64_t> observed;
  ProgramOptimizer optimizer(ProgramOptimizeOption{ProgramOptimizeMode::kMultithread});
  optimizer.AddPass(std::make_unique<RecordingPass>(observed, 13U, ge::SUCCESS));
  optimizer.AddPass(std::make_unique<RecordingPass>(observed, 17U, ge::PARAM_INVALID));
  optimizer.AddPass(std::make_unique<RecordingPass>(observed, 31U, ge::SUCCESS));
  ProgramInfo program;
  EXPECT_EQ(optimizer.Run(program), ge::PARAM_INVALID);
  EXPECT_EQ(observed, (std::vector<uint64_t>{0U, 13U}));
  EXPECT_EQ(program.exec_const_hash, 17U);
}

ge::graphStatus BindSyncStream(KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  const auto *streams = context->GetInputValue<gert::TypedContinuousVector<aclrtStream> *>(1U);
  if (streams == nullptr || streams->GetSize() == 0U) {
    return ge::GRAPH_FAILED;
  }
  const auto stream = streams->GetData()[0U];
  context->GetOutput(0U)->Set(stream, nullptr);
  events[0U] = 0U;
  events[1U] = 0U;
  events[2U] = reinterpret_cast<uintptr_t>(stream);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus MarkSyncLaunch(KernelContext *context) {
  context->GetInputValue<uintptr_t *>(0U)[0U] = 1U;
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus MarkSyncOutput(KernelContext *context) {
  if (context->GetInputValue<aclrtStream>(1U) == nullptr) {
    return ge::GRAPH_FAILED;
  }
  context->GetInputValue<uintptr_t *>(0U)[0U] = 2U;
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveSyncRun(KernelContext *context) {
  ++context->GetInputValue<uintptr_t *>(0U)[1U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2BindSyncTestStream).RunFunc(BindSyncStream);
REGISTER_KERNEL(Om2ObserveSyncRun).RunFunc(ObserveSyncRun);

void AddProbe(ProgramBlock &block, const char *type, std::vector<KernelPortInfo> inputs = {},
              std::vector<KernelPortInfo> outputs = {}) {
  inputs.insert(inputs.begin(), {0U, Om2ValueType::kVoidPtr});
  AddKernel(block, type, std::move(inputs), std::move(outputs));
}

class SyncObserver final : public ge::AclRuntimeStub {
 public:
  explicit SyncObserver(const uintptr_t &marker) : marker_(marker), previous_(ge::AclRuntimeStub::GetInstance()) {
    ge::AclRuntimeStub::Install(this);
    auto &registry = KernelRegistry::GetInstance();
    for (const auto &entry : std::vector<std::pair<const char *, KernelRegistry::KernelFunc>>{
             {"LaunchKernelV2", MarkSyncLaunch}, {"EnsureTensorAtOutMemory", MarkSyncOutput}}) {
      const auto *original = registry.FindKernelInfo(entry.first);
      if (original == nullptr) {
        ADD_FAILURE() << "Missing sync probe kernel " << entry.first;
        continue;
      }
      originals_.emplace_back(entry.first, *original);
      auto replacement = *original;
      replacement.func.run_func = entry.second;
      registry.RegisterKernel(entry.first, std::move(replacement));
    }
  }

  ~SyncObserver() override {
    if (stream_ != nullptr) {
      (void)aclrtDestroyStream(stream_);
    }
    for (const auto &entry : originals_) {
      KernelRegistry::GetInstance().RegisterKernel(entry.first, entry.second);
    }
    ge::AclRuntimeStub::Install(previous_);
  }

  aclError CreateStream() {
    return aclrtCreateStreamWithConfig(&stream_, 0U, 0U);
  }

  aclError aclrtSynchronizeStreamWithTimeout(aclrtStream stream, int32_t timeout) override {
    if (stream == stream_) {
      synchronized_at.push_back(marker_);
      return ACL_SUCCESS;
    }
    return previous_->aclrtSynchronizeStreamWithTimeout(stream, timeout);
  }

  aclrtStream Stream() const {
    return stream_;
  }

  std::vector<uintptr_t> synchronized_at;

 private:
  std::vector<std::pair<std::string, KernelRegistry::KernelInfo>> originals_;
  const uintptr_t &marker_;
  ge::AclRuntimeStub *const previous_;
  aclrtStream stream_ = nullptr;
};

using SyncStreamElideSoUT = ge::om2_test::DynamicPackageTest;

void PrepareSyncElideProgram(ProgramInfo &program, uint32_t &duplicate, uint32_t &after_launch,
                             uint32_t &protected_sync) {
  program.resources = program_body_fixture::LifecycleProgram().resources;
  program.chains[0U].source_kind = ChainSourceKind::kRuntimeBinding;
  program.chains[0U].binding_kind = ChainBindingKind::kRtSession;
  program.chains[0U].binding_phase = ChainBindingPhase::kLoad;
  program.chains[kStream0].source_kind = ChainSourceKind::kKernelOutput;
  auto &main = program.main;
  AddProbe(main, "Om2BindSyncTestStream", {StreamPort(kStreamBinding)}, {StreamPort(kStream0)});
  AddSync(main);
  duplicate = AddSync(main);
  AddProbe(main, "LaunchKernelV2");
  after_launch = AddSync(main);
  AddProbe(main, "EnsureTensorAtOutMemory", {StreamPort(kStream0)});
  protected_sync = AddSync(main);
  AddProbe(main, "Om2ObserveSyncRun");
}

void CheckSyncElideRun(const ProgramInfo &program, ge::om2_test::GeneratedModelRunner &runner, SyncObserver &observer,
                       const std::array<uintptr_t, 3U> &events, bool optimize) {
  observer.synchronized_at.clear();
  GertModelRunConfig run;
  ASSERT_EQ(runner.RunAsync(observer.Stream(), run), ACL_SUCCESS);
  const auto expected = optimize ? std::vector<uintptr_t>{0U, 1U, 2U} : std::vector<uintptr_t>{0U, 0U, 1U, 2U};
  EXPECT_EQ(observer.synchronized_at, expected);
  EXPECT_EQ(events[1U], 1U);
  EXPECT_EQ(std::count_if(program.main.kernels.begin(), program.main.kernels.end(),
                          [](const auto &kernel) { return kernel.impl_type != KernelImplType::kEmptyImpl; }),
            optimize ? 7U : 8U);
  EXPECT_EQ(events[2U], reinterpret_cast<uintptr_t>(observer.Stream()));
}

TEST_F(SyncStreamElideSoUT, RemovesOnlyRedundantSyncFromGeneratedDirectSteps) {
  // slow_test_limit = 9000
  // Compiles generated model SOs as part of this test.
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig",
        "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
        "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  SyncProgram fixture;
  auto &program = fixture.program;
  uint32_t duplicate = 0U, after_launch = 0U, protected_sync = 0U;
  PrepareSyncElideProgram(program, duplicate, after_launch, protected_sync);

  ScopedSyncLogLevel trace;
  std::array<uintptr_t, 3U> events{};
  SyncObserver observer(events[0U]);
  ASSERT_EQ(observer.CreateStream(), ACL_SUCCESS);
  for (const bool optimize : {false, true}) {
    SCOPED_TRACE(optimize);
    if (optimize) {
      ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
      fixture.ExpectElided(duplicate, true);
      fixture.ExpectElided(after_launch, false);
      fixture.ExpectElided(protected_sync, false);
    }
    ProgramBodyCodegenOption option;
    option.model_name = optimize ? "sync_elide_optimized" : "sync_elide_baseline";
    option.source_file_name = option.model_name + ".cpp";
    option.makefile_file_name = "Makefile";
    ProgramBodyCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
    GertModelDataFile so;
    ASSERT_EQ(ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so,
                                                    false),
              ge::SUCCESS);
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = events.data();
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(CheckSyncElideRun(program, runner, observer, events, optimize));
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

TEST(SyncStreamElidePassUT, RegisteredCustomKernelWithoutStreamPortsRetainsSync) {
  constexpr auto *type = "Om2SyncElideTestCustom";
  ASSERT_NE(KernelRegistry::GetInstance().FindKernelInfo(type), nullptr);
  SyncProgram fixture;
  auto &main = fixture.program.main;
  AddSync(main);
  const auto custom = AddKernel(main, type);
  main.kernels[custom].is_custom_kernel = true;
  const auto after = AddSync(main);

  ASSERT_NO_FATAL_FAILURE(fixture.Optimize(false));
  fixture.ExpectElided(after, false);
}
}  // namespace
}  // namespace om2
}  // namespace gert
