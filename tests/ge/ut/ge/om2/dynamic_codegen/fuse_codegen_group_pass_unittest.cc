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
#include <cstdio>
#include <dlfcn.h>
#include <unistd.h>

#include "common/om2/dynamic_codegen/pass/fuse_codegen_group_pass.h"
#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "exe_graph/runtime/continuous_vector.h"
#include "program_body_codegen_fixture.h"
#include "stub/gert_runtime_stub.h"

namespace gert {
namespace om2 {
namespace {
class FuseProbe final : public KernelCodeBuilder {
 public:
  explicit FuseProbe(std::string body) : body_(std::move(body)) {}
  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }
  ge::graphStatus GenerateKernelCode(const std::string &symbol, std::string &code) const override {
    code = "  aclError " + symbol + "() {\n" + body_ + "    return kOk;\n  }\n";
    return ge::GRAPH_SUCCESS;
  }

 private:
  const std::string body_;
};

ProgramInfo NewFuseProgram() {
  ProgramInfo program;
  program.resources = program_body_fixture::LifecycleProgram().resources;
  program.main.root_region_index = 0U;
  program.main.regions.resize(1U);
  program.chains.resize(8U);
  for (uint32_t i = 0U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, i + 1U, ChainSourceKind::kKernelOutput};
  }
  program.chains[0U] = {0U, 1U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad,
                        ChainBindingKind::kRtSession};
  return program;
}

void AppendFuseKernel(ProgramBlock &block, KernelProgramInfo kernel) {
  ProgramStep step;
  step.kernel_index = static_cast<uint32_t>(block.kernels.size());
  kernel.execution_node_name = kernel.kernel_type + std::to_string(step.kernel_index);
  block.kernels.push_back(std::move(kernel));
  block.regions[0U].steps.push_back(step);
}

void AppendGenerated(ProgramBlock &block, const std::string &body = "", const std::vector<uint32_t> &inputs = {},
                     const std::vector<uint32_t> &outputs = {}) {
  KernelProgramInfo kernel;
  kernel.kernel_type = "Om2FuseProbe";
  kernel.impl_type = KernelImplType::kCodegenImpl;
  kernel.code_builder = std::make_shared<FuseProbe>(body);
  for (const auto chain : inputs) {
    kernel.inputs.push_back({chain, "input", Om2ValueType::kUnknown});
  }
  for (const auto chain : outputs) {
    kernel.outputs.push_back({chain, "output", Om2ValueType::kUnknown});
  }
  AppendFuseKernel(block, std::move(kernel));
}

void AppendEmpty(ProgramBlock &block, const char *type = "SyncStream") {
  KernelProgramInfo kernel;
  kernel.kernel_type = type;
  kernel.impl_type = KernelImplType::kEmptyImpl;
  AppendFuseKernel(block, std::move(kernel));
}

void ExpectGroup(const SerialFusedGroupPlan &group, const uint32_t region, const size_t begin, const size_t end,
                 const std::vector<uint32_t> &localized = {}) {
  EXPECT_EQ(group.region_index, region);
  EXPECT_EQ(group.step_begin, begin);
  EXPECT_EQ(group.step_end, end);
  EXPECT_EQ(group.localized_chains, localized);
}

void ExpectSamePlan(const std::vector<SerialFusedGroupPlan> &first, const std::vector<SerialFusedGroupPlan> &second) {
  ASSERT_EQ(first.size(), second.size());
  for (size_t i = 0U; i < first.size(); ++i) {
    ASSERT_NO_FATAL_FAILURE(ExpectGroup(second[i], first[i].region_index, first[i].step_begin, first[i].step_end,
                                        first[i].localized_chains));
  }
}

TEST(FuseCodegenGroupPassUT, BridgesEmptyKernelsAndStopsAtRunFuncAndControlFlow) {
  auto program = NewFuseProgram();
  auto &main = program.main;
  AppendEmpty(main);
  AppendGenerated(main);
  AppendEmpty(main, "AllocBatchHbm");
  AppendGenerated(main);
  AppendEmpty(main, "FreeBatchHbm");
  KernelProgramInfo run_func;
  run_func.kernel_type = "FreeMemory";
  AppendFuseKernel(main, run_func);
  AppendGenerated(main);
  AppendGenerated(main);
  ProgramStep control;
  control.kind = ProgramStepKind::kIf;
  main.regions[0U].steps.push_back(control);
  AppendGenerated(main);
  AppendEmpty(main);
  AppendGenerated(main);
  AppendEmpty(main);
  control.kind = ProgramStepKind::kWhile;
  main.regions[0U].steps.push_back(control);
  AppendGenerated(main);
  AppendGenerated(main);
  AppendEmpty(main);
  bool changed = false;
  ASSERT_EQ(FuseCodegenGroupPass().Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  const auto &groups = program.serial_fused_groups;
  ASSERT_EQ(groups.size(), 4U);
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[0U], 0U, 1U, 4U));
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[1U], 0U, 6U, 8U));
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[2U], 0U, 9U, 12U));
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[3U], 0U, 14U, 16U));
}

TEST(FuseCodegenGroupPassUT, LimitsGroupsToSixteenGeneratedMembersAndExcludesTrailingEmpty) {
  auto program = NewFuseProgram();
  for (size_t i = 0U; i < 34U; ++i) {
    AppendGenerated(program.main);
    AppendEmpty(program.main);
  }
  bool changed = false;
  ASSERT_EQ(FuseCodegenGroupPass().Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  const auto &groups = program.serial_fused_groups;
  ASSERT_EQ(groups.size(), 3U);
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[0U], 0U, 0U, 31U));
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[1U], 0U, 32U, 63U));
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[2U], 0U, 64U, 67U));
}

TEST(FuseCodegenGroupPassUT, PlansEachRegionSkipsSingletonsAndIgnoresLifecycleBlocks) {
  auto program = NewFuseProgram();
  AppendGenerated(program.main);
  AppendEmpty(program.main);
  program.main.regions.resize(2U);
  AppendGenerated(program.main);
  AppendGenerated(program.main);
  auto &root = program.main.regions[0U].steps;
  program.main.regions[1U].steps.assign(root.end() - 2U, root.end());
  root.resize(2U);
  for (auto *block : {&program.init, &program.deinit}) {
    block->regions.resize(1U);
    AppendGenerated(*block);
    AppendGenerated(*block);
  }
  bool changed = false;
  ASSERT_EQ(FuseCodegenGroupPass().Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  const auto &groups = program.serial_fused_groups;
  ASSERT_EQ(groups.size(), 1U);
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[0U], 1U, 0U, 2U));
}

TEST(FuseCodegenGroupPassUT, LocalizesOnlyExclusiveInternalKernelOutputChains) {
  for (size_t scenario = 0U; scenario < 10U; ++scenario) {
    SCOPED_TRACE(scenario);
    auto program = NewFuseProgram();
    AppendGenerated(program.main, "", {}, {1U});
    AppendGenerated(program.main);
    AppendGenerated(program.main, "", {1U});
    if (scenario == 1U) {
      program.chains[1U].source_kind = ChainSourceKind::kConstant;
    } else if (scenario == 2U) {
      program.chains[1U].source_kind = ChainSourceKind::kModelInput;
    } else if (scenario == 3U) {
      program.chains[1U].source_kind = ChainSourceKind::kModelOutput;
    } else if (scenario == 4U) {
      program.main.kernels[0U].output_policy = OutputCreatePolicy::kCodegenImpl;
    } else if (scenario == 5U) {
      program.init.kernels.push_back(program.main.kernels[0U]);
    } else if (scenario == 6U) {
      program.deinit.kernels.push_back(program.main.kernels[2U]);
    } else if (scenario == 7U) {
      program.main.kernels[1U].inputs = program.main.kernels[2U].inputs;
    } else if (scenario == 8U) {
      program.main.kernels[1U].outputs = program.main.kernels[0U].outputs;
    } else if (scenario == 9U) {
      program.chains[1U].source_kind = ChainSourceKind::kRuntimeBinding;
    }
    bool changed = false;
    ASSERT_EQ(FuseCodegenGroupPass().Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
    const auto &groups = program.serial_fused_groups;
    ASSERT_EQ(groups.size(), 1U);
    ASSERT_NO_FATAL_FAILURE(
        ExpectGroup(groups[0U], 0U, 0U, 3U, scenario == 0U ? std::vector<uint32_t>{1U} : std::vector<uint32_t>{}));
  }
}

TEST(FuseCodegenGroupPassUT, ExcludesIfSelectorAndChainsWhosePeerIsOutsideGroup) {
  auto program = NewFuseProgram();
  AppendGenerated(program.main, "", {2U}, {1U, 3U});
  AppendGenerated(program.main, "", {1U});
  ProgramStep selector;
  selector.kind = ProgramStepKind::kIf;
  selector.if_info.selector_chain_index = 1U;
  program.main.regions[0U].steps.push_back(selector);
  KernelProgramInfo outside;
  outside.kernel_type = "OtherProducerConsumer";
  outside.inputs = {{3U, "input", Om2ValueType::kUnknown}};
  outside.outputs = {{2U, "output", Om2ValueType::kUnknown}};
  AppendFuseKernel(program.main, std::move(outside));
  bool changed = false;
  ASSERT_EQ(FuseCodegenGroupPass().Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  const auto &groups = program.serial_fused_groups;
  ASSERT_EQ(groups.size(), 1U);
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(groups[0U], 0U, 0U, 2U));
}

TEST(FuseCodegenGroupPassUT, StoresDeterministicPlanAndIsIdempotentWithoutChangingKernels) {
  auto program = NewFuseProgram();
  AppendGenerated(program.main, "", {}, {5U, 1U});
  AppendEmpty(program.main);
  AppendGenerated(program.main, "", {1U, 5U});
  const auto kernels = program.main.kernels;
  FuseCodegenGroupPass pass;
  EXPECT_STREQ(pass.Name(), "FuseCodegenGroup");
  bool changed = false;
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  EXPECT_TRUE(changed);
  EXPECT_TRUE(program.has_serial_fused_groups);
  const auto planned = program.serial_fused_groups;
  ASSERT_EQ(planned.size(), 1U);
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(planned[0U], 0U, 0U, 3U, {1U, 5U}));
  changed = true;
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  EXPECT_FALSE(changed);
  ASSERT_NO_FATAL_FAILURE(ExpectSamePlan(planned, program.serial_fused_groups));
  ASSERT_EQ(program.main.kernels.size(), kernels.size());
  for (size_t i = 0U; i < kernels.size(); ++i) {
    EXPECT_EQ(program.main.kernels[i].impl_type, kernels[i].impl_type);
    EXPECT_EQ(program.main.kernels[i].code_builder, kernels[i].code_builder);
  }
}

TEST(FuseCodegenGroupPassUT, EmptyPlanIsRecordedAndRemainsIdempotent) {
  auto program = NewFuseProgram();
  AppendEmpty(program.main);
  AppendGenerated(program.main);
  AppendEmpty(program.main);
  program.serial_fused_groups.resize(1U);
  FuseCodegenGroupPass pass;
  bool changed = false;
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  EXPECT_TRUE(changed);
  EXPECT_TRUE(program.has_serial_fused_groups);
  EXPECT_TRUE(program.serial_fused_groups.empty());
  changed = true;
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{}, changed), ge::SUCCESS);
  EXPECT_FALSE(changed);
}

TEST(FuseCodegenGroupPassUT, MultiThreadBypassesSerialPlanning) {
  auto program = NewFuseProgram();
  AppendGenerated(program.main);
  AppendGenerated(program.main);
  FuseCodegenGroupPass pass;
  bool changed = true;
  ASSERT_EQ(pass.Run(program, ProgramOptimizeOption{3U}, changed), ge::SUCCESS);
  EXPECT_FALSE(changed);
  EXPECT_FALSE(program.has_serial_fused_groups);
  EXPECT_TRUE(program.serial_fused_groups.empty());
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{3U}).Run(program), ge::SUCCESS);
  EXPECT_FALSE(program.has_serial_fused_groups);
  EXPECT_TRUE(program.serial_fused_groups.empty());
}

TEST(FuseCodegenGroupPassUT, OptimizerPlansAcrossElidedSyncStream) {
  auto program = NewFuseProgram();
  KernelProgramInfo sync;
  sync.kernel_type = "SyncStream";
  sync.inputs = {{7U, "stream", Om2ValueType::kRtStreamTPtr}};
  program.chains[7U].binding_kind = ChainBindingKind::kStream;
  AppendFuseKernel(program.main, sync);
  AppendGenerated(program.main);
  AppendFuseKernel(program.main, sync);
  AppendGenerated(program.main);
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  EXPECT_EQ(program.main.kernels[0U].impl_type, KernelImplType::kRunFuncImpl);
  EXPECT_EQ(program.main.kernels[2U].impl_type, KernelImplType::kEmptyImpl);
  ASSERT_TRUE(program.has_serial_fused_groups);
  ASSERT_EQ(program.serial_fused_groups.size(), 1U);
  ASSERT_NO_FATAL_FAILURE(ExpectGroup(program.serial_fused_groups[0U], 0U, 1U, 4U));
}

class FuseModelRunner {
 public:
  ~FuseModelRunner() {
    if (model_ != nullptr) {
      (void)Unload();
    }
    if (library_ != nullptr) {
      (void)dlclose(library_);
    }
  }
  void Open(const GertModelDataFile &so) {
    char path[] = "/tmp/ge-om2-step24-fuse-XXXXXX";
    const int fd = mkstemp(path);
    ASSERT_GE(fd, 0);
    FILE *file = fdopen(fd, "wb");
    ASSERT_NE(file, nullptr);
    const auto written = std::fwrite(so.data.get(), 1U, so.data_size, file);
    ASSERT_EQ(std::fclose(file), 0);
    library_ = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    (void)unlink(path);
    ASSERT_EQ(written, so.data_size);
    ASSERT_NE(library_, nullptr) << dlerror();
    load_ = reinterpret_cast<decltype(load_)>(dlsym(library_, "GertModelLoad"));
    run_ = reinterpret_cast<decltype(run_)>(dlsym(library_, "GertModelRun"));
    unload_ = reinterpret_cast<decltype(unload_)>(dlsym(library_, "GertModelUnload"));
    ASSERT_NE(load_, nullptr);
    ASSERT_NE(run_, nullptr);
    ASSERT_NE(unload_, nullptr);
  }
  aclError Load(const ProgramInfo &program, void **io) {
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = io;
    dynamic.exec_const_data = program.exec_const_blob.empty() ? nullptr : program.exec_const_blob.data();
    dynamic.exec_const_size = program.exec_const_blob.size();
    GertModelLoadConfig config;
    config.dynamic_config = &dynamic;
    GertModelLoadOutput output;
    return load_(&config, &model_, &output);
  }
  aclError Run() {
    GertModelRunConfig config;
    GertModelRunOutput output;
    return run_(model_, &config, &output);
  }
  aclError Unload() {
    GertModelUnloadConfig config;
    GertModelUnloadOutput output;
    const auto ret = unload_(model_, &config, &output);
    model_ = nullptr;
    return ret;
  }

 private:
  void *library_ = nullptr;
  GertModelHandle model_ = nullptr;
  decltype(&GertModelLoad) load_ = nullptr;
  decltype(&GertModelRun) run_ = nullptr;
  decltype(&GertModelUnload) unload_ = nullptr;
};

class FuseCodegenGroupSoUT : public ge::om2_test::DynamicPackageTest {
 protected:
  void SetUp() override {
    DynamicPackageTest::SetUp();
    ge::GetThreadLocalContext().SetGraphOption(
        {{"ge.buildConfig",
          "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
          "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  }
};

std::string FuseSource(const ProgramBodyCodegenResult &generated) {
  std::string source;
  for (const auto &artifact : generated.artifacts) {
    source.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  return source;
}

TEST_F(FuseCodegenGroupSoUT, GeneratorFusesOnlyWithExplicitPassPlan) {
  auto program = NewFuseProgram();
  AppendGenerated(program.main, "    chains_[1U].GetValue<uint64_t>() = 17U;\n", {}, {1U});
  AppendEmpty(program.main);
  AppendGenerated(program.main, "    chains_[2U].GetValue<uint64_t>() = chains_[1U].GetValue<uint64_t>();\n", {1U},
                  {2U});
  EXPECT_FALSE(program.has_serial_fused_groups);
  ProgramBodyCodegenOption option;
  option.model_name = "fuse_explicit_plan";
  option.interface_file_name = "fuse_explicit_plan.h";
  option.source_file_name = "fuse_explicit_plan.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult unplanned;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, unplanned), ge::SUCCESS);
  EXPECT_FALSE(program.has_serial_fused_groups);
  EXPECT_TRUE(program.serial_fused_groups.empty());
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_TRUE(program.has_serial_fused_groups);
  ProgramBodyCodegenResult planned;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, planned), ge::SUCCESS);
  EXPECT_EQ(FuseSource(unplanned).find("aclError main_fused_r0_s0()"), std::string::npos);
  EXPECT_NE(FuseSource(unplanned).find("aclError RunKernelImplM0()"), std::string::npos);
  EXPECT_NE(FuseSource(planned).find("aclError main_fused_r0_s0()"), std::string::npos);
}

class FuseSyncObserver final : public ge::AclRuntimeStub {
 public:
  FuseSyncObserver() : previous_(ge::AclRuntimeStub::GetInstance()) {
    ge::AclRuntimeStub::Install(this);
  }
  ~FuseSyncObserver() override {
    ge::AclRuntimeStub::Install(previous_);
  }
  aclError aclrtSynchronizeStreamWithTimeout(aclrtStream stream, int32_t) override {
    if (stream == reinterpret_cast<aclrtStream>(0x123U)) {
      ++sync_count;
    }
    return ACL_SUCCESS;
  }
  size_t sync_count = 0U;

 private:
  ge::AclRuntimeStub *const previous_;
};

void PrepareFuseEmptyBatchConstant(ProgramInfo &program) {
  auto sizes = ContinuousVector::Create<size_t>(0U);
  ASSERT_NE(sizes, nullptr);
  ASSERT_EQ(reinterpret_cast<ContinuousVector *>(sizes.get())->SetSize(0U), ge::GRAPH_SUCCESS);
  ExecConstPacker packer;
  ASSERT_EQ(packer.Add(2U, sizes.get(), sizeof(ContinuousVector), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  program.chains[2U].source_kind = ChainSourceKind::kConstant;
}

void BuildFuseAcrossEmptyBatch(ProgramInfo &program, const bool with_sync) {
  KernelProgramInfo sync;
  sync.kernel_type = "SyncStream";
  sync.inputs = {{6U, "stream", Om2ValueType::kUnknown}};
  if (with_sync) {
    program.init.regions.resize(1U);
    program.init.root_region_index = 0U;
    AppendGenerated(program.init, "    chains_[6U].Set(reinterpret_cast<void *>(0x123U), nullptr);\n", {}, {6U});
    AppendFuseKernel(program.main, sync);
  }
  AppendGenerated(program.main, R"(    auto **io = chains_[0U].GetValue<void **>();
    chains_[1U].GetValue<uint64_t>() = *static_cast<uint64_t *>(io[0U]) + 5U;
)",
                  {}, {1U});
  if (with_sync) {
    AppendFuseKernel(program.main, sync);
  }
  KernelProgramInfo alloc;
  alloc.kernel_type = "AllocBatchHbm";
  alloc.output_policy = OutputCreatePolicy::kOutputsCreator;
  alloc.inputs = {{4U, "allocator", Om2ValueType::kUnknown}, {2U, "sizes", Om2ValueType::kUnknown}};
  alloc.outputs = {{3U, "addrs", Om2ValueType::kUnknown}};
  AppendFuseKernel(program.main, alloc);
  KernelProgramInfo free;
  free.kernel_type = "FreeBatchHbm";
  free.inputs = {{3U, "addrs", Om2ValueType::kUnknown}};
  AppendFuseKernel(program.main, free);
  AppendGenerated(program.main,
                  R"(    auto *addrs = chains_[3U].GetPointer<gert::ContinuousVector>();
    if (addrs == nullptr || addrs->GetSize() != 0U) {
      return kFailed;
    }
    chains_[5U].GetValue<uint64_t>() = 11U;
)" + std::string("    if (main_direct_steps_.size() != ") +
                      (with_sync ? "2U" : "1U") + ") {\n      return kFailed;\n    }\n",
                  {3U}, {5U});
  AppendGenerated(program.main, R"(    auto **io = chains_[0U].GetValue<void **>();
    *static_cast<uint64_t *>(io[1U]) = chains_[1U].GetValue<uint64_t>() + chains_[5U].GetValue<uint64_t>();
)",
                  {1U, 5U});
  AppendFuseKernel(program.main, free);
}

void CheckFuseAcrossEmptyBatch(ProgramInfo &program, const bool with_sync) {
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_TRUE(program.has_serial_fused_groups);
  ASSERT_EQ(program.serial_fused_groups.size(), 1U);
  ASSERT_NO_FATAL_FAILURE(
      ExpectGroup(program.serial_fused_groups[0U], 0U, with_sync ? 1U : 0U, with_sync ? 7U : 5U, {1U, 5U}));
  const size_t offset = with_sync ? 2U : 0U;
  for (const size_t index : {1U, 2U, 5U}) {
    EXPECT_EQ(program.main.kernels[index + offset].impl_type, KernelImplType::kEmptyImpl);
  }
  if (with_sync) {
    EXPECT_EQ(program.main.kernels[0U].impl_type, KernelImplType::kRunFuncImpl);
    EXPECT_EQ(program.main.kernels[2U].impl_type, KernelImplType::kEmptyImpl);
  }
  EXPECT_EQ(program.main.kernels[1U + offset].output_policy, OutputCreatePolicy::kCodegenImpl);
}

void GenerateFuseAcrossEmptyBatch(ProgramInfo &program, const bool with_sync, ProgramBodyCodegenOption &option,
                                  ProgramBodyCodegenResult &generated) {
  option.model_name = "fuse_codegen_group";
  option.interface_file_name = "fuse_codegen_group.h";
  option.source_file_name = "fuse_codegen_group.cpp";
  option.makefile_file_name = "Makefile";
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  const auto source = FuseSource(generated);
  EXPECT_NE(source.find(with_sync ? "aclError main_fused_r0_s1()" : "aclError main_fused_r0_s0()"), std::string::npos);
  EXPECT_NE(source.find(with_sync ? "kMainSequence[] = {0U,1073741824U,};" : "kMainSequence[] = {1073741824U,};"),
            std::string::npos);
  EXPECT_NE(source.find("gert::Chain fused_chain_1{};"), std::string::npos);
  EXPECT_NE(source.find("gert::Chain fused_chain_5{};"), std::string::npos);
  EXPECT_EQ(source.find("gert::Chain fused_chain_3{};"), std::string::npos);
  EXPECT_NE(source.find("InitEmptyBatchHbmOutput(chains_[3U])"), std::string::npos);
  for (size_t i = 0U; i < program.main.kernels.size(); ++i) {
    EXPECT_EQ(source.find("aclError RunKernelImplM" + std::to_string(i) + "()"), std::string::npos);
  }
}

void ExecuteFuseAcrossEmptyBatch(ProgramInfo &program, const bool with_sync, const ProgramBodyCodegenOption &option,
                                 const ProgramBodyCodegenResult &generated, FuseSyncObserver &observer) {
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  uint64_t input = 7U;
  uint64_t output = 0U;
  std::array<void *, 2U> io{&input, &output};
  FuseModelRunner runner;
  ASSERT_NO_FATAL_FAILURE(runner.Open(so));
  ASSERT_EQ(runner.Load(program, io.data()), ACL_SUCCESS);
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(output, 23U);
  input = 19U;
  ASSERT_EQ(runner.Run(), ACL_SUCCESS);
  EXPECT_EQ(output, 35U);
  EXPECT_EQ(observer.sync_count, with_sync ? 2U : 0U);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

void RunFuseAcrossEmptyBatch(const bool with_sync) {
  GertRuntimeStub runtime;
  FuseSyncObserver observer;
  auto program = NewFuseProgram();
  ASSERT_NO_FATAL_FAILURE(PrepareFuseEmptyBatchConstant(program));
  ASSERT_NO_FATAL_FAILURE(BuildFuseAcrossEmptyBatch(program, with_sync));
  ASSERT_NO_FATAL_FAILURE(CheckFuseAcrossEmptyBatch(program, with_sync));
  ProgramBodyCodegenOption option;
  ProgramBodyCodegenResult generated;
  ASSERT_NO_FATAL_FAILURE(GenerateFuseAcrossEmptyBatch(program, with_sync, option, generated));
  ASSERT_NO_FATAL_FAILURE(ExecuteFuseAcrossEmptyBatch(program, with_sync, option, generated, observer));
}

TEST_F(FuseCodegenGroupSoUT, FullOptimizerFusesAcrossEmptyBatchInRealSo) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  ASSERT_NO_FATAL_FAILURE(RunFuseAcrossEmptyBatch(false));
}

TEST_F(FuseCodegenGroupSoUT, FullOptimizerFusesAcrossPrunedSyncAndEmptyBatchInRealSo) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  ASSERT_NO_FATAL_FAILURE(RunFuseAcrossEmptyBatch(true));
}
}  // namespace
}  // namespace om2
}  // namespace gert
