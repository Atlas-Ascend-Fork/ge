/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#ifndef GE_OM2_TEST_M2_SPARSE_IMPLS_FIXTURE_H_
#define GE_OM2_TEST_M2_SPARSE_IMPLS_FIXTURE_H_

// Included inside program_body_codegen_unittest.cc's test namespace.
constexpr char kM2SparseBindingProbe[] = R"(
namespace om2 {
namespace {
size_t m2_normal_calls = 0U;
size_t m2_debug_calls = 0U;
ge::graphStatus M2Normal(gert::KernelContext *) { ++m2_normal_calls; return ge::GRAPH_SUCCESS; }
ge::graphStatus M2Debug(gert::KernelContext *) { ++m2_debug_calls; return ge::GRAPH_SUCCESS; }
template <bool Trace>
int M2SelectedView(Exec &serial, bool pair) {
  auto bindings = *serial.plan_->bindings;
  const RunKernelFunc normal[]{M2Normal};
  const RunKernelFunc debug[]{M2Debug};
  const SparseImplDef records[]{{2U, pair ? 1U : 0U, 0U}, {0U, 0U, 0U}};
  KernelDef defs[3]{};
  defs[2U].impl_type = kCodegenImpl;
  if (pair) { defs[0U].impl_type = kCodegenImpl; }
  const ExecCallDef single{0U, 6U, nullptr, 0U, 2U, {}};
  const ExecCallDef calls[]{{0U, 2U, nullptr, 0U, 0U, {}}, {2U, 2U, nullptr, 0U, 2U, {}}};
  const uint32_t chains[6]{};
  bindings.calls = pair ? GeneratedArrayRef<ExecCallDef>{calls, 2U} : GeneratedArrayRef<ExecCallDef>{&single, 1U};
  bindings.chain_ids = {chains, pair ? 4U : 6U};
  bindings.arg_count = 8U;
  bindings.phase_impls[0U] = {records, pair ? 2U : 1U};
  bindings.phase_impls[1U] = {nullptr, 0U};
  bindings.phase_impls[2U] = {nullptr, 0U};
  bindings.normal_functions = {normal, 1U};
  bindings.debug_functions = {debug, 1U};
  auto model = *serial.plan_->model;
  model.program.init = {defs, 3U};
  model.program.main = {nullptr, 0U};
  model.program.deinit = {nullptr, 0U};
  auto plan = *serial.plan_;
  plan.model = &model;
  plan.bindings = &bindings;
  const ExecView view{serial.chains_, {nullptr, nullptr, nullptr}, {0U, 0U, 0U}, 0U, &plan};
  Exec local(serial.runtime_, view);
  local.InitExecCalls();
  local.template InitSparseImpls<Trace>();
  const auto &dense = local.bound_phase_impls_[0U];
  const auto &bound = dense[2U];
  const size_t offset = pair ? 4U : 0U;
  if (dense.size() != 3U || dense[1U].fn != nullptr || dense[1U].ctx != nullptr ||
      bound.ctx != reinterpret_cast<gert::KernelContext *>(&local.bound_args_[offset]) ||
      bound.fn != (Trace ? M2Debug : M2Normal)) { return 1; }
  const auto *args = reinterpret_cast<const Exec::BoundArg *>(bound.ctx);
  if (args[0U].self != &local || args[1U].definition != &bindings.calls[pair ? 1U : 0U]) { return 2; }
  const auto *stable = dense.data();
  if (local.template RunKernelImplDispatch<Trace>(0U, 2U) != kOk ||
      local.template RunKernelImplDispatch<Trace>(0U, 2U) != kOk) { return 3; }
  return stable == dense.data() ? 0 : 4;
}
}
int32_t CheckDualFixture(Exec &serial) {
  if (M2SelectedView<false>(serial, false) != 0 || M2SelectedView<false>(serial, true) != 0 ||
      M2SelectedView<true>(serial, false) != 0 || M2SelectedView<true>(serial, true) != 0) { return 1; }
  return m2_normal_calls == 4U && m2_debug_calls == 4U ? 0 : 2;
}
}
)";

const char *M2SparseBindingProbe() {
  return kM2SparseBindingProbe;
}

TEST_F(ProgramBodyCodegenUT, M2SparseBindingsPreserveIdsCallIdsAndSelectedTrace) {
  // slow_test_limit = 20000
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  ProgramVariants variants;
  variants.serial = LifecycleProgram();
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  const auto option = DualOption("m2_sparse_binding_probe");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so, M2SparseBindingProbe()));
  ASSERT_NO_FATAL_FAILURE(RunProbeLifecycle(so, generated.exec_const_blob, true));
}

TEST_F(ProgramBodyCodegenUT, M2SparseIntegerTablesShareValuesIndependentlyOfBodies) {
  codegen_detail::DynamicProgramModel serial;
  serial.init.resize(3U);
  serial.init[2U].impl_type = KernelImplType::kCodegenImpl;
  serial.init[2U].exec_call_index = 0U;
  codegen_detail::SharedExecBody body;
  body.symbol = "Exec_M2";
  serial.shared_bodies.push_back(body);
  serial.exec_calls.resize(1U);
  auto mt = serial;
  mt.shared_bodies[0U].symbol = "Exec_M2Different";
  codegen_detail::SharedPlanData shared;
  const auto first = codegen_detail::EmitViewExecBindings(serial, "", false, shared);
  const auto second = codegen_detail::EmitViewExecBindings(mt, "Mt", false, shared);
  const std::regex binding(R"(k(?:Mt)?InitImpls = (::om2::shared_data::kSharedArray[0-9]+);)");
  std::smatch left;
  std::smatch right;
  ASSERT_TRUE(std::regex_search(first, left, binding));
  ASSERT_TRUE(std::regex_search(second, right, binding));
  EXPECT_EQ(left[1U].str(), right[1U].str());
  EXPECT_NE(first.find("&Exec_M2"), std::string::npos);
  EXPECT_NE(second.find("&Exec_M2Different"), std::string::npos);
  mt.exec_calls.push_back(mt.exec_calls[0U]);
  mt.init[2U].exec_call_index = 1U;
  const auto different = codegen_detail::EmitViewExecBindings(mt, "Other", false, shared);
  EXPECT_NE(shared.MovedSource().find("{2U, 1U, 0U}"), std::string::npos);
  EXPECT_NE(different.find("kOtherInitImpls"), std::string::npos);
}

uint32_t M2InitOutputCreator(const ge::FastNode *, KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  ++events[0U];
  auto *resource = new uintptr_t *(events);
  context->GetOutput(0U)->Set(resource, [](void *pointer) {
    auto *owned = static_cast<uintptr_t **>(pointer);
    ++(*owned)[4U];
    delete owned;
  });
  return events[6U] == 1U ? ge::GRAPH_FAILED : ge::GRAPH_SUCCESS;
}

uint32_t M2MainOutputCreator(const ge::FastNode *, KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events[1U] != 1U || context->GetInputPointer<gert::GertTensorData>(1U) == nullptr ||
      context->GetInputPointer<gert::GertTensorData>(2U) == nullptr || context->GetInputValue<void *>(3U) != nullptr) {
    return ge::GRAPH_PARAM_INVALID;
  }
  ++events[2U];
  return events[6U] == 2U ? ge::GRAPH_FAILED : ge::GRAPH_SUCCESS;
}

uint32_t M2OutputRun(KernelContext *) {
  return ge::GRAPH_SUCCESS;
}

uint32_t M2LaterOutputCreator(const ge::FastNode *, KernelContext *context) {
  auto *events = context->GetInputValue<uintptr_t *>(0U);
  if (events[0U] != 1U || events[1U] != 1U || events[2U] != 1U || events[3U] != 0U) {
    return ge::GRAPH_FAILED;
  }
  ++events[3U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2M2InitOutput).RunFunc(RecordUnexpectedLoadKernelRun).OutputsCreator(M2InitOutputCreator);
REGISTER_KERNEL(Om2M2MainOutput).RunFunc(M2OutputRun).OutputsCreator(M2MainOutputCreator);
REGISTER_KERNEL(Om2M2LaterOutput).RunFunc(M2OutputRun).OutputsCreator(M2LaterOutputCreator);

ProgramInfo M2OutputProgram() {
  auto program = program_body_fixture::MixedOutputInitProgram();
  program.init.kernels[0U].kernel_type = "Om2M2InitOutput";
  program.main.kernels[1U].kernel_type = "Om2M2MainOutput";
  program.main.kernels[2U].kernel_type = "Om2M2LaterOutput";
  program.deinit = {};
  for (auto *block : {&program.init, &program.main}) {
    auto &steps = block->regions[0U].steps;
    steps.clear();
    for (uint32_t i = 0U; i < block->kernels.size(); ++i) {
      if (block->kernels[i].impl_type == KernelImplType::kEmptyImpl) {
        continue;
      }
      ProgramStep step;
      step.kernel_index = i;
      steps.push_back(step);
    }
  }
  return program;
}

void M2CompileOutputFixture(GertModelDataFile &so, std::vector<uint8_t> &blob) {
  ProgramVariants variants;
  variants.serial = M2OutputProgram();
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  const auto option = DualOption("m2_sparse_output_actions");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  const auto source = OutputArtifactText(generated, option.source_file_name);
  const std::regex tables(R"(const OutputInitAction kOutputInitActions\[\] = \{([\s\S]*?)\n\};)");
  size_t count = 0U;
  for (auto it = std::sregex_iterator(source.begin(), source.end(), tables); it != std::sregex_iterator(); ++it) {
    const auto body = (*it)[1U].str();
    EXPECT_EQ(body.find("{0U,"), std::string::npos);
    EXPECT_EQ(static_cast<size_t>(std::count(body.begin(), body.end(), '\n')), 3U);
    ++count;
  }
  ASSERT_EQ(count, 2U);
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
  blob = std::move(generated.exec_const_blob);
}

void M2CheckOutputExecution(const GertModelDataFile &so, const std::vector<uint8_t> &blob, uint32_t failure) {
  std::array<uintptr_t, 7U> events{};
  events[6U] = failure;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  dynamic.exec_const_data = blob.data();
  dynamic.exec_const_size = blob.size();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  const auto ret = runner.Load(load);
  if (failure != 0U) {
    EXPECT_EQ(ret, ACL_ERROR_FAILURE);
    EXPECT_EQ(events, (failure == 1U ? std::array<uintptr_t, 7U>{1U, 0U, 0U, 0U, 1U, 0U, 1U}
                                     : std::array<uintptr_t, 7U>{1U, 1U, 1U, 0U, 1U, 0U, 2U}));
    return;
  }
  ASSERT_EQ(ret, ACL_SUCCESS) << runner.Error();
  EXPECT_EQ(events, (std::array<uintptr_t, 7U>{1U, 1U, 1U, 1U, 0U, 2U, 0U}));
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(events, (std::array<uintptr_t, 7U>{1U, 1U, 1U, 1U, 1U, 2U, 0U}));
}

TEST_F(ProgramBodyCodegenUT, M2SparseOutputsKeepCreatorSpecialAndCleanupOrder) {
  // slow_test_limit = 20000
  GertModelDataFile so;
  std::vector<uint8_t> blob;
  ASSERT_NO_FATAL_FAILURE(M2CompileOutputFixture(so, blob));
  for (const char *workers : {"1", "3"}) {
    const ge::om2_test::ScopedEnvVar selected_workers("MAX_RUNTIME_CORE_NUMBER", workers);
    for (const uint32_t failure : {0U, 1U, 2U}) {
      SCOPED_TRACE(std::string(workers) + "/" + std::to_string(failure));
      ASSERT_NO_FATAL_FAILURE(M2CheckOutputExecution(so, blob, failure));
    }
  }
}

TEST_F(ProgramBodyCodegenUT, M2SparseOutputsDescribeOnlySpecialActionsInPhaseOrder) {
  ProgramVariants variants;
  variants.serial = M2OutputProgram();
  const auto option = DualOption("m2_action_fields");
  ProgramVariantsCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  const auto source = OutputArtifactText(generated, option.source_file_name);
  EXPECT_NE(source.find("{serial_view::kOutputInitActions, 3U}"), std::string::npos);
  EXPECT_NE(source.find("{1U, false, 3U, 0U}"), std::string::npos);
  EXPECT_NE(source.find("{2U, true, 0U, 0U}"), std::string::npos);
  EXPECT_NE(source.find("{3U, true, 0U, 0U}"), std::string::npos);
}

uint32_t M2ReuseBarrier(KernelContext *context) {
  ++context->GetInputValue<T9FusedHost *>(0U)->calls[2U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2M2ReuseBarrier).RunFunc(M2ReuseBarrier);

ProgramInfo M2ReusedDirectProgram(bool second_pair) {
  auto program = program_body_fixture::RegistryBindingProgram(false);
  program.main.kernels.clear();
  auto &steps = program.main.regions[0U].steps;
  steps.clear();
  for (uint32_t i = 0U; i < 2U; ++i) {
    KernelProgramInfo kernel;
    kernel.execution_node_name = "m2_reused_" + std::to_string(i);
    kernel.kernel_type = "M2ReusedMember";
    kernel.impl_type = KernelImplType::kCodegenImpl;
    kernel.output_policy = OutputCreatePolicy::kTemporary;
    kernel.inputs = {{0U, Om2ValueType::kVoidPtr}};
    kernel.code_builder = std::make_shared<T9MemberBuilder>(i);
    program.main.kernels.push_back(std::move(kernel));
  }
  KernelProgramInfo barrier;
  barrier.execution_node_name = "m2_reuse_barrier";
  barrier.output_policy = OutputCreatePolicy::kTemporary;
  program_body_fixture::UseRegisteredKernel(barrier, "Om2M2ReuseBarrier", {{0U, Om2ValueType::kVoidPtr}});
  program.main.kernels.push_back(std::move(barrier));
  for (const uint32_t index : {0U, 1U, 2U, 0U}) {
    ProgramStep step;
    step.kernel_index = index;
    steps.push_back(step);
  }
  if (second_pair) {
    ProgramStep step;
    step.kernel_index = 1U;
    steps.push_back(step);
  }
  EXPECT_EQ(ProgramOptimizer(ProgramOptimizeOption{ProgramOptimizeMode::kSerial}).Run(program), ge::SUCCESS);
  EXPECT_EQ(program.serial_fused_groups.size(), second_pair ? 2U : 1U);
  return program;
}

void M2AddReuseHelper(ProgramBodyCodegenResult &generated, const ProgramBodyCodegenOption &option) {
  for (auto &artifact : generated.artifacts) {
    if (std::string(GertGetStr(artifact.file_name)) != option.source_file_name) {
      continue;
    }
    std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    EXPECT_NE(source.find("Exec_Fused2_"), std::string::npos);
    const auto where = source.find("namespace om2 {");
    ASSERT_NE(where, std::string::npos);
    source.insert(where + std::strlen("namespace om2 {"), R"(
struct T9FusedHost { uint64_t calls[3]; uint64_t fail; };
static ge::graphStatus Om2T9Member(gert::Chain &chain, uint32_t member) {
  ++chain.GetValue<T9FusedHost *>()->calls[member];
  return ge::GRAPH_SUCCESS;
}
)");
    artifact.data = GertMakeFileData(source.data(), source.size());
    artifact.data_size = source.size();
    return;
  }
  FAIL() << "model artifact missing";
}

TEST_F(ProgramBodyCodegenUT, M2SparseDirectAllowsOriginalIdsInFusedAndStandaloneUses) {
  // slow_test_limit = 20000
  const ge::om2_test::ScopedEnvVar serial_load("MAX_RUNTIME_CORE_NUMBER", "1");
  for (const bool second_pair : {false, true}) {
    SCOPED_TRACE(second_pair);
    ProgramVariants variants;
    variants.serial = M2ReusedDirectProgram(second_pair);
    const auto option = DualOption(second_pair ? "m2_reuse_two_fused" : "m2_reuse_fused_and_single");
    ProgramVariantsCodegenResult generated;
    ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
    ASSERT_NO_FATAL_FAILURE(M2AddReuseHelper(generated, option));
    GertModelDataFile so;
    ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
    T9FusedHost host;
    ge::om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(so)) << runner.Error();
    GertModelDynamicLoadConfig dynamic;
    dynamic.rt_session = &host;
    dynamic.exec_const_data = generated.exec_const_blob.data();
    dynamic.exec_const_size = generated.exec_const_blob.size();
    GertModelLoadConfig load;
    load.dynamic_config = &dynamic;
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_EQ(host.calls[0U], 2U);
    EXPECT_EQ(host.calls[1U], second_pair ? 2U : 1U);
    EXPECT_EQ(host.calls[2U], 1U);
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}
#endif
