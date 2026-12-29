/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_DUAL_TESTS_H_
#define GE_TESTS_OM2_PROGRAM_BODY_DUAL_TESTS_H_

constexpr char kDualBindingProbe[] = R"(
namespace om2 {
int32_t CheckDualFixture(Om2DynamicProgramBody &serial) {
  if (serial.plan_ != kModelPlans.serial || serial.model_.chains.count != 6U ||
      kModelPlans.multithread == nullptr || kModelPlans.input == nullptr || kModelPlans.input->roles.count != 3U ||
      kModelPlans.input->control != nullptr ||
      kModelPlan.exec_const.size != kMtPlan.exec_const.size ||
      kModelPlan.exec_const.hash != kMtPlan.exec_const.hash ||
      kModelPlan.exec_const.entries[0].blob_offset == kMtPlan.exec_const.entries[0].blob_offset) { return 1; }
  for (const auto role : kModelPlans.input->roles) {
    if (role != multithread::InputRole::kNormal) { return 1; }
  }
  if (serial.chains_[3].GetValue<uint64_t>() != 17U) { return 2; }
  std::vector<gert::Chain> chains(6U);
  chains[3].Set(reinterpret_cast<void *>(99U), nullptr);
  Exec *body = nullptr;
  {
    const ExecView temporary{chains.data(), {nullptr, nullptr, nullptr}, {0U, 3U, 0U}, 0U, &kMtPlan};
    if (kMtPlan.exec.create(serial.runtime_, temporary, body) != 0 || body == nullptr) { return 3; }
  }
  std::unique_ptr<Exec> owned(body);
  if (body->plan_ != &kMtPlan || body->RunKernelImplDispatch(1U, 1U) != 0 ||
      chains[5].GetValue<uint64_t>() != 99U || body->RunKernelImplDispatch(1U, 2U) != 0 ||
      chains[4].GetValue<uint64_t>() != 99U || kMtPlan.exec.main(*body, nullptr) == 0) { return 4; }
  return 0;
}
}
)";

TEST_F(ProgramBodyCodegenUT, DualViewSingleSoPreservesSerialFusionAndOwnsMtBindings) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  variants.serial.chains.resize(6U);
  for (uint32_t i = 3U; i < 6U; ++i) {
    variants.serial.chains[i] = {i, i == 3U ? ChainSourceKind::kConstant : ChainSourceKind::kKernelOutput};
  }
  for (const auto &pair : {std::make_pair(3U, 4U), std::make_pair(4U, 5U)}) {
    variants.serial.main.kernels.push_back(program_body_fixture::PointKernel({pair.first}, {pair.second}));
    ProgramStep step;
    step.kernel_index = variants.serial.main.kernels.size() - 1U;
    variants.serial.main.regions[0U].steps.push_back(step);
  }
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  variants.multithread->main.kernels[1U] = program_body_fixture::PointKernel({3U}, {5U});
  variants.multithread->main.kernels[2U] = program_body_fixture::PointKernel({5U}, {4U});
  for (auto *program : {&variants.serial, variants.multithread.get()}) {
    ExecConstPacker packer;
    const uint64_t value = program == &variants.serial ? 17U : 99U;
    ASSERT_EQ(packer.Add(3U, &value, sizeof(value), false), ge::GRAPH_SUCCESS);
    ASSERT_EQ(packer.Finalize(*program), ge::GRAPH_SUCCESS);
  }
  ProgramOptimizeOption serial_option;
  serial_option.mode = ProgramOptimizeMode::kSerial;
  ASSERT_EQ(ProgramOptimizer(serial_option).Run(variants.serial), ge::GRAPH_SUCCESS);
  ASSERT_FALSE(variants.serial.serial_fused_groups.empty());
  const auto option = DualOption("dual_binding_probe");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  EXPECT_EQ(generated.exec_const_blob.size(), 32U);
  const auto source = OutputArtifactText(generated, option.source_file_name);
  EXPECT_EQ(source.find("kMainWorkerCount"), std::string::npos);
  EXPECT_EQ(source.find("kMainWorkerRows"), std::string::npos);
  EXPECT_NE(source.find("Exec_Fused2"), std::string::npos);
  const auto body = source.find("static ge::graphStatus Exec_PointFromInputs(");
  ASSERT_NE(body, std::string::npos);
  EXPECT_EQ(source.find("static ge::graphStatus Exec_PointFromInputs(", body + 1U), std::string::npos);
  const std::string probe = kDualBindingProbe;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, probe));
  ASSERT_NO_FATAL_FAILURE(RunProbeLifecycle(so, generated.exec_const_blob, true));
}

TEST_F(ProgramBodyCodegenUT, DualViewEmptySerialConstantsStillValidateMtOnlyPayload) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  variants.multithread->chains.push_back({3U, ChainSourceKind::kConstant});
  ExecConstPacker packer;
  ASSERT_EQ(packer.Add(3U, "mt-only", 8U, true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(*variants.multithread), ge::GRAPH_SUCCESS);
  const auto option = DualOption("dual_empty_constants_probe");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  ASSERT_FALSE(generated.exec_const_blob.empty());
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  GertModelDynamicLoadConfig dynamic;
  GertModelLoadConfig load;
  std::array<uintptr_t, 10U> events{};
  dynamic.rt_session = events.data();
  dynamic.exec_const_size = generated.exec_const_blob.size();
  dynamic.exec_const_data = generated.exec_const_blob.data();
  load.dynamic_config = &dynamic;
  generated.exec_const_blob[0] ^= 1U;
  {
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    EXPECT_NE(runner.Load(load), ACL_SUCCESS);
    EXPECT_EQ(events[0], 0U);
  }
  generated.exec_const_blob[0] ^= 1U;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, DualViewInitializersUseOneSymbolTableAndRejectCorruptConstants) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = program_body_fixture::MixedOutputInitProgram();
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  // Empty id 0 still owns output initialization, but is omitted from the collected execution sequence.
  auto &main = variants.multithread->main;
  auto &steps = main.regions[main.root_region_index].steps;
  steps.clear();
  for (const uint32_t index : {1U, 2U}) {
    ProgramStep step;
    step.kernel_index = index;
    steps.push_back(step);
  }
  const auto option = DualOption("dual_initializer_probe");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  const auto table = OutputArtifactText(generated, "runtime/om2_dyn_runtime_init.h");
  for (const auto *symbol : {"InitEmptyBatchHbmOutput", "InitLightweightIdentityOutput", "InitCopyFlowTensorOutput"}) {
    const auto first = table.find(symbol);
    ASSERT_NE(first, std::string::npos);
    EXPECT_EQ(table.find(symbol, first + std::strlen(symbol)), std::string::npos);
  }
  auto empty_string = variants.serial;
  empty_string.chains.push_back({static_cast<uint32_t>(empty_string.chains.size()), ChainSourceKind::kConstant});
  ExecConstPacker packer;
  ASSERT_EQ(packer.Add(empty_string.chains.back().index, nullptr, 0U, true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(empty_string), ge::GRAPH_SUCCESS);
  variants.serial = empty_string;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  EXPECT_TRUE(generated.exec_const_blob.empty());
  ++variants.serial.exec_const_hash;
  EXPECT_NE(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  EXPECT_TRUE(generated.artifacts.empty());
  EXPECT_TRUE(generated.exec_const_blob.empty());
}

constexpr char kDualPrivateCacheProbe[] = R"(
namespace om2 {
int32_t CheckDualFixture(Om2DynamicProgramBody &serial) {
  if (serial.plan_->bindings->private_chain_base != 3U || serial.resolve_caches_.size() != 1U ||
      serial.chains_[3].GetValue<void *>() != &serial.resolve_caches_[0]) { return 1; }
  std::vector<gert::Chain> chains(kMtPlan.model->chains.count);
  Exec *body = nullptr;
  const ExecView view{chains.data(), {nullptr, nullptr, nullptr}, {0U, 2U, 0U}, 0U, &kMtPlan};
  if (kMtPlan.exec.create(serial.runtime_, view, body) != 0) { return 2; }
  std::unique_ptr<Exec> owned(body);
  if (kMtPlan.exec.init(*body) != 0 || body->plan_->bindings->private_chain_base != 4U ||
      body->resolve_caches_.size() != 2U || chains[4].GetValue<void *>() != &body->resolve_caches_[0] ||
      chains[5].GetValue<void *>() != &body->resolve_caches_[1] ||
      &body->resolve_caches_[0] == &serial.resolve_caches_[0]) { return 3; }
  return 0;
}
}
)";

TEST_F(ProgramBodyCodegenUT, DualViewPrivateCacheUsesSelectedSuffixAndStableStorage) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = BoundResolveProgram();
  variants.multithread = std::make_unique<ProgramInfo>(BoundResolveProgram());
  auto &mt = *variants.multithread;
  mt.chains[3U] = {3U, ChainSourceKind::kKernelOutput};
  mt.chains.push_back({4U, ChainSourceKind::kKernelPrivate});
  mt.main.kernels[0U].code_builder = CreateCacheableResolveFuncHandleCodeBuilder(4U, 0U, 0U, 0U, 0U, 2U, false);
  mt.chains.push_back({5U, ChainSourceKind::kKernelPrivate});
  auto second = mt.main.kernels[0U];
  second.outputs = {{3U, Om2ValueType::kVoidPtr}};
  second.code_builder = CreateCacheableResolveFuncHandleCodeBuilder(5U, 0U, 0U, 0U, 0U, 3U, false);
  mt.main.kernels.push_back(second);
  ProgramStep step;
  step.kernel_index = 1U;
  mt.main.regions[0U].steps.push_back(step);
  const auto option = DualOption("dual_private_cache_probe");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  // This fixture probes binding and cache creation, without invoking the fake resolver inputs.
  for (auto &artifact : generated.artifacts) {
    if (option.source_file_name == GertGetStr(artifact.file_name)) {
      auto source = OutputArtifactText(generated, option.source_file_name);
      const auto begin = source.find("  aclError RunMainProgram() {\n");
      const auto deinit = source.find("  aclError RunDeInitProgram()", begin);
      const auto end = source.rfind("  template <bool Trace = false>", deinit);
      ASSERT_NE(begin, std::string::npos);
      ASSERT_NE(end, std::string::npos);
      source.replace(begin, end - begin, "  aclError RunMainProgram() {\n    return kOk;\n  }\n");
      artifact.data = GertMakeFileData(source.data(), source.size());
      artifact.data_size = source.size();
    }
  }
  const std::string probe = kDualPrivateCacheProbe;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, probe));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<uintptr_t, 10U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

constexpr char kDualIfProbe[] = R"(
namespace om2 {
int32_t CheckDualFixture(Om2DynamicProgramBody &serial) {
  std::vector<gert::Chain> chains(7U);
  chains[3].Set(reinterpret_cast<void *>(99U), nullptr);
  chains[6].Set(nullptr, nullptr);
  Exec *body = nullptr;
  const ExecView view{chains.data(), {nullptr, nullptr, nullptr}, {0U, 3U, 0U}, 0U, &kMtPlan};
  if (kMtPlan.exec.create(serial.runtime_, view, body) != 0) { return 1; }
  std::unique_ptr<Exec> owned(body);
  uint32_t value = 1U;
  if (body->RunMtCondition(1U) != 0 || chains[4].GetValue<uint64_t>() != 99U ||
      body->ReadMtSelector(1U, value) != 0 || value != 0U || body->RunMtIsland(1U) != 0 ||
      chains[5].GetValue<uint64_t>() != 99U || body->RunMtCondition(0U) == 0) { return 2; }
  return 0;
}
}
)";

TEST_F(ProgramBodyCodegenUT, DualViewRetainsEveryRootIfConditionAndIslandWithoutWorkerNumbers) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  variants.serial.chains.resize(7U);
  for (uint32_t i = 3U; i < 7U; ++i) {
    variants.serial.chains[i] = {i, (i == 3U || i == 6U) ? ChainSourceKind::kConstant : ChainSourceKind::kKernelOutput};
  }
  auto &main = variants.serial.main;
  main.kernels.push_back(program_body_fixture::PointKernel({3U}, {4U}));
  main.kernels.push_back(program_body_fixture::PointKernel({4U}, {5U}));
  main.plan_type = ProgramPlanType::kStructuredTopological;
  main.regions.resize(3U);
  ProgramStep condition;
  condition.kernel_index = 1U;
  main.regions[1U].steps.push_back(condition);
  ProgramStep branch;
  branch.kernel_index = 2U;
  main.regions[2U].steps.push_back(branch);
  ProgramStep select;
  select.kind = ProgramStepKind::kIf;
  select.condition_region_index = 1U;
  select.if_info.condition_region_index = 1U;
  select.if_info.selector_chain_index = 6U;
  select.if_info.selector_value_type = Om2ValueType::kUInt32T;
  select.if_info.branches.push_back({0U, 2U});
  main.regions[0U].steps.push_back(select);  // root step 1, independent of runtime dispatch numbering.
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  for (auto *program : {&variants.serial, variants.multithread.get()}) {
    ExecConstPacker packer;
    const uint64_t value = 17U;
    const uint32_t selector = 0U;
    ASSERT_EQ(packer.Add(3U, &value, sizeof(value), false), ge::GRAPH_SUCCESS);
    ASSERT_EQ(packer.Add(6U, &selector, sizeof(selector), false), ge::GRAPH_SUCCESS);
    ASSERT_EQ(packer.Finalize(*program), ge::GRAPH_SUCCESS);
  }
  const auto option = DualOption("dual_if_probe");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  const auto source = OutputArtifactText(generated, option.source_file_name);
  EXPECT_NE(source.find("RunMtConditionS1()"), std::string::npos);
  EXPECT_NE(source.find("RunMtIslandS1()"), std::string::npos);
  EXPECT_EQ(source.find("kMainWorkerRows"), std::string::npos);
  const std::string probe = kDualIfProbe;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, probe));
  ASSERT_NO_FATAL_FAILURE(RunProbeLifecycle(so, generated.exec_const_blob, false));
}

TEST_F(ProgramBodyCodegenUT, DualViewOptionalMtAndArtifactsAreIndependentOfCompileThreadCount) {
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  auto option = DualOption("dual_serial_only_probe");
  option.reserved_thread_num = 1U;
  ProgramVariantsCodegenResult first;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, first), ge::SUCCESS);
  const auto source = OutputArtifactText(first, option.source_file_name);
  EXPECT_NE(source.find("{&kModelPlan, nullptr, nullptr}"), std::string::npos);
  EXPECT_EQ(source.find("kMtPlan"), std::string::npos);
  for (size_t n : {size_t{0U}, size_t{3U}, size_t{10U}, size_t{256U}, size_t{257U}, SIZE_MAX}) {
    option.reserved_thread_num = n;
    ProgramVariantsCodegenResult next;
    ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, next), ge::SUCCESS);
    ASSERT_EQ(next.artifacts.size(), first.artifacts.size());
    EXPECT_EQ(next.exec_const_blob, first.exec_const_blob);
    for (size_t i = 0U; i < first.artifacts.size(); ++i) {
      EXPECT_EQ(std::string(GertGetStr(next.artifacts[i].file_name)), GertGetStr(first.artifacts[i].file_name));
      ASSERT_EQ(next.artifacts[i].data_size, first.artifacts[i].data_size);
      EXPECT_EQ(std::memcmp(next.artifacts[i].data.get(), first.artifacts[i].data.get(), first.artifacts[i].data_size),
                0);
    }
  }
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(first, option, so));
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<uintptr_t, 10U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, PlainKernelNamesRoundTripEveryByteThroughRealSevenTuSo) {
  // slow_test_limit = 20000
  const ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  variants.serial.chains.push_back({3U, ChainSourceKind::kKernelOutput});
  auto point = program_body_fixture::PointKernel({0U}, {3U});
  point.execution_node_name.clear();
  for (uint32_t byte = 0U; byte < 256U; ++byte) {
    point.execution_node_name.push_back(static_cast<char>(byte));
    point.execution_node_name += "70";
  }
  variants.serial.main.kernels.push_back(point);
  ProgramStep step;
  step.kernel_index = 1U;
  variants.serial.main.regions[0U].steps.push_back(step);
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  const auto option = DualOption("plain_kernel_bytes");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  const std::string probe = R"(
namespace om2 {
int32_t CheckDualFixture(Exec &) {
  for (const auto *plan : {&kModelPlan, &kMtPlan}) {
    const auto &kernel = plan->model->program.main[1U];
    const auto *name = reinterpret_cast<const unsigned char *>(kernel.execution_node_name);
    for (uint32_t byte = 0U; byte < 256U; ++byte) {
      if (name[3U * byte] != byte || name[3U * byte + 1U] != '7' || name[3U * byte + 2U] != '0') { return 1; }
    }
    if (name[768U] != 0U || kernel.is_custom_kernel || kernel.inputs.size != 1U || kernel.outputs.size != 1U) {
      return 2;
    }
  }
  return 0;
}
}
)";
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, probe));
  ASSERT_NO_FATAL_FAILURE(RunProbeLifecycle(so, generated.exec_const_blob, true));
}

#endif  // GE_TESTS_OM2_PROGRAM_BODY_DUAL_TESTS_H_
