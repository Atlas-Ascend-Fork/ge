/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include "program_body_codegen_fixture.h"
#include "common/om2/dynamic_codegen/info_collect/exec_const_packer.h"
#include "common/om2/dynamic_codegen/pass/program_optimizer.h"

namespace gert {
namespace om2 {
namespace {
ProgramBodyCodegenOption CoverageOptions() {
  ProgramBodyCodegenOption option;
  option.model_name = "constant_coverage";
  option.interface_file_name = "constant_coverage.h";
  option.source_file_name = "constant_coverage.cpp";
  option.makefile_file_name = "Makefile";
  option.emit_makefile = false;
  return option;
}

std::string GeneratedText(const ProgramBodyCodegenResult &result) {
  std::string text;
  for (const auto &artifact : result.artifacts) {
    text.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  return text;
}

ProgramInfo ConstantProgram() {
  auto program = program_body_fixture::RegistryBindingProgram(false);
  program.main = {};
  program.main.regions.resize(1U);
  program.main.root_region_index = 0U;
  program.chains.resize(1U);
  program.chains[0].source_kind = ChainSourceKind::kConstant;
  program.chains[0].binding_kind = ChainBindingKind::kNone;
  program.chains[0].binding_phase = ChainBindingPhase::kNone;
  return program;
}

CustomConstRestoreDescriptor StringRestore(const std::string &initializer, const std::string &payload) {
  CustomConstRestoreDescriptor descriptor;
  descriptor.chain_index = 0U;
  descriptor.producer_name = "restored_constant";
  descriptor.initializer = initializer;
  descriptor.payload.assign(payload.begin(), payload.end());
  descriptor.payload.push_back(0U);
  return descriptor;
}

TEST(ProgramCodegenCoverage, EmitsCustomRestoreFunctionAndParsedTensorData) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"aicpu_host_proc_func", "&InitAicpuHostProcFuncConst,"},
      {"tensor_data_offset", "&InitTensorDataOffsetConst,"},
      {"process_local_pointer", "&InitProcessLocalPointerConst,"},
      {"null_pointer", "&InitNullPointerConst,"},
      {"CustomRestore", "&CustomRestore,"},
      {"gert_tensor_data", "(const GertTensorDataConstDef[]){ {0ULL, 0ULL, 0, -1LL} }"},
      {"gert_tensor_data_object", "(const TensorDataObjectConstDef[]){ {0ULL, 0ULL, 0} }"}};
  for (const auto &item : cases) {
    auto program = ConstantProgram();
    const auto payload = item.first == "gert_tensor_data_object" ? "0,0,0" : "0,0,0,-1";
    program.custom_const_chains.push_back(StringRestore(item.first, payload));
    ProgramBodyCodegenResult result;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_NE(GeneratedText(result).find(item.second), std::string::npos) << item.first;
  }
}

TEST(ProgramCodegenCoverage, RejectsMalformedCustomRestorePayloadsWithoutArtifacts) {
  std::vector<CustomConstRestoreDescriptor> cases = {StringRestore("", "value"),
                                                     StringRestore("gert_tensor", "short"),
                                                     StringRestore("gert_tensor_data", "not,a,tensor"),
                                                     StringRestore("gert_tensor_data", "0,0,-1,0"),
                                                     StringRestore("gert_tensor_data_object", "0,0,0,trailing"),
                                                     StringRestore("gert_tensor_data_object", "0,1,-1")};
  auto missing_terminator = StringRestore("null_pointer", "0");
  missing_terminator.payload.pop_back();
  cases.push_back(missing_terminator);
  missing_terminator.payload.clear();
  cases.push_back(missing_terminator);
  for (const auto &descriptor : cases) {
    SCOPED_TRACE(descriptor.initializer);
    auto program = ConstantProgram();
    program.custom_const_chains = {descriptor};
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, EmitsBinaryCustomPayloadAndEscapedString) {
  auto program = ConstantProgram();
  auto descriptor = StringRestore("CustomBytes", "");
  descriptor.payload_is_string = false;
  descriptor.payload = {2U, 4U, 255U};
  program.custom_const_chains = {descriptor};
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_NE(GeneratedText(result).find("&CustomBytes, (const uint8_t[]){2U, 4U, 255U}"), std::string::npos);
  program.custom_const_chains = {StringRestore("CustomRestore", "quote\" slash\\ line\n")};
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_NE(GeneratedText(result).find("quote\\\" slash\\\\ line\\n"), std::string::npos);
}

TEST(ProgramCodegenCoverage, EmitsExecConstTableAlongsideCustomRestore) {
  auto program = ConstantProgram();
  program.chains.push_back({1U, 2U, ChainSourceKind::kConstant});
  program.custom_const_chains = {StringRestore("null_pointer", "0")};
  ExecConstPacker packer;
  const uint32_t scalar = 123456789U;
  ASSERT_EQ(packer.Add(1U, &scalar, sizeof(scalar), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("&InitNullPointerConst, "), std::string::npos);
  EXPECT_NE(text.find("kExecConstEntries{{\n  {1U, 0ULL, 0ULL, 4ULL, false, true}"), std::string::npos);
  EXPECT_NE(text.find("kExecConstTotalSize = " + std::to_string(program.exec_const_blob.size()) + "ULL"),
            std::string::npos);
  EXPECT_NE(text.find("kExecConstHash = " + std::to_string(program.exec_const_hash) + "ULL"), std::string::npos);
  EXPECT_EQ(text.find("123456789"), std::string::npos);
}

class FusionCoverageBuilder final : public KernelCodeBuilder {
 public:
  explicit FusionCoverageBuilder(std::string body) : body_(std::move(body)) {}
  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }
  ge::graphStatus GenerateKernelCode(const std::string &symbol, std::string &code) const override {
    code = "  aclError " + symbol + "() {\n" + body_ + "  }\n";
    return ge::GRAPH_SUCCESS;
  }
  ge::graphStatus GenerateOutputsCreatorCode(std::string &code) const override {
    code = "CreateCoverageOutput()";
    return ge::GRAPH_SUCCESS;
  }

 private:
  std::string body_;
};

ProgramInfo FusionProgram(const std::string &producer_return = "kOk") {
  auto program = ConstantProgram();
  program.chains[0].source_kind = ChainSourceKind::kKernelOutput;
  KernelProgramInfo producer;
  producer.execution_node_name = "producer";
  producer.kernel_type = "FusionProducer";
  producer.impl_type = KernelImplType::kCodegenImpl;
  producer.output_policy = OutputCreatePolicy::kTemporary;
  producer.outputs = {{0U, "intermediate", Om2ValueType::kInt32T}};
  producer.code_builder = std::make_shared<FusionCoverageBuilder>(
      "    *chains_[0U].GetPointer<int32_t>() = 29;\n    return " + producer_return + ";\n");
  auto consumer = producer;
  consumer.execution_node_name = "consumer";
  consumer.kernel_type = "FusionConsumer";
  consumer.inputs = producer.outputs;
  consumer.outputs.clear();
  consumer.code_builder = std::make_shared<FusionCoverageBuilder>(
      "    if (*chains_[0U].GetPointer<int32_t>() != 29) { return kFailed; }\n    return kOk;\n");
  program.main.kernels = {producer, consumer};
  ProgramStep first;
  first.kernel_index = 0U;
  ProgramStep second;
  second.kernel_index = 1U;
  program.main.regions = {{0U, "fusion", {first, second}}};
  program.main.root_region_index = 0U;
  program.main.kernel_dependencies = {{0U, 1U}};
  return program;
}

TEST(ProgramCodegenCoverage, FusesProducerConsumerWithLocalIntermediateAndFallthrough) {
  ProgramBodyCodegenResult result;
  auto program = FusionProgram();
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("gert::Chain fused_chain_0{};"), std::string::npos);
  EXPECT_NE(text.find("*fused_chain_0.GetPointer<int32_t>() = 29;"), std::string::npos);
  EXPECT_NE(text.find("if (*fused_chain_0.GetPointer<int32_t>() != 29) { return kFailed; }"), std::string::npos);
  EXPECT_NE(text.find("break;"), std::string::npos);
  EXPECT_NE(text.find("{1073741824U, &DirectThunkF0}"), std::string::npos);
  EXPECT_NE(text.find("return self->DirectImplStatus(self->RunKernelImplF0());"), std::string::npos);
  EXPECT_EQ(text.find("return RunKernelImplF0();"), std::string::npos);
}

TEST(ProgramCodegenCoverage, FusesUnconnectedGeneratedWorkInGroupsOfAtMostSixteen) {
  auto program = FusionProgram();
  auto kernel = program.main.kernels.front();
  kernel.inputs.clear();
  kernel.outputs.clear();
  kernel.code_builder = std::make_shared<FusionCoverageBuilder>("    return kOk;\n");
  program.main.kernels.clear();
  program.main.regions[0].steps.clear();
  program.main.kernel_dependencies.clear();
  for (uint32_t i = 0U; i < 35U; ++i) {
    kernel.execution_node_name = "independent_" + std::to_string(i);
    program.main.kernels.push_back(kernel);
    ProgramStep step;
    step.kernel_index = i;
    program.main.regions[0].steps.push_back(step);
  }
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  for (const auto *name : {"main_fused_r0_s0", "main_fused_r0_s16", "main_fused_r0_s32"}) {
    EXPECT_NE(text.find(std::string("aclError ") + name + "()"), std::string::npos);
  }
  EXPECT_EQ(text.find("aclError RunKernelImplM"), std::string::npos);
  EXPECT_NE(text.find("std::array<DirectImplDef, 3U>"), std::string::npos);
}

TEST(ProgramCodegenCoverage, RegisteredKernelsSeparateButEmptyKernelsBridgeSerialFusedGroups) {
  auto program = FusionProgram();
  auto middle = program.main.kernels.front();
  middle.execution_node_name = "registered_middle";
  middle.kernel_type = "NoOp";
  middle.impl_type = KernelImplType::kRunFuncImpl;
  middle.code_builder.reset();
  middle.inputs.clear();
  middle.outputs.clear();
  program.main.kernels.push_back(middle);
  auto &steps = program.main.regions[0].steps;
  ProgramStep registered;
  registered.kernel_index = 2U;
  steps.insert(steps.begin() + 1U, registered);
  for (const auto kind : {KernelImplType::kRunFuncImpl, KernelImplType::kEmptyImpl}) {
    program.main.kernels[2].impl_type = kind;
    ProgramBodyCodegenResult result;
    ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    const bool fused = GeneratedText(result).find("aclError main_fused_") != std::string::npos;
    EXPECT_EQ(fused, kind == KernelImplType::kEmptyImpl);
  }
}

TEST(ProgramCodegenCoverage, LocalizesNonadjacentMembersButPreservesCreatorHeldOutput) {
  auto program = FusionProgram();
  auto middle = program.main.kernels.front();
  middle.execution_node_name = "unconnected_middle";
  middle.inputs.clear();
  middle.outputs.clear();
  middle.code_builder = std::make_shared<FusionCoverageBuilder>("    return kOk;\n");
  program.main.kernels.push_back(middle);
  ProgramStep step;
  step.kernel_index = 2U;
  program.main.regions[0].steps.insert(program.main.regions[0].steps.begin() + 1U, step);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_NE(GeneratedText(result).find("gert::Chain fused_chain_0{};"), std::string::npos);
  program.main.kernels[0].output_policy = OutputCreatePolicy::kCodegenImpl;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_EQ(GeneratedText(result).find("gert::Chain fused_chain_0{};"), std::string::npos);
  EXPECT_NE(GeneratedText(result).find("CreateCoverageOutput()"), std::string::npos);
  EXPECT_NE(GeneratedText(result).find("aclError main_fused_r0_s0()"), std::string::npos);
}

TEST(ProgramCodegenCoverage, PreservesUnfusedCodeWhenReturnCannotBeRewritten) {
  ProgramBodyCodegenResult result;
  auto program = FusionProgram("ACL_SUCCESS");
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_EQ(text.find("gert::Chain fused_chain_0{};"), std::string::npos);
  EXPECT_NE(text.find("*chains_[0U].GetPointer<int32_t>() = 29;"), std::string::npos);
  EXPECT_NE(text.find("return ACL_SUCCESS;"), std::string::npos);
}

TEST(ProgramCodegenCoverage, KeepsSharedIntermediateGlobal) {
  auto program = FusionProgram();
  program.main.kernels[1].inputs.push_back(program.main.kernels[1].inputs.front());
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_EQ(text.find("gert::Chain fused_chain_0{};"), std::string::npos);
  EXPECT_NE(text.find("*chains_[0U].GetPointer<int32_t>() = 29;"), std::string::npos);
}

TEST(ProgramCodegenCoverage, EmitsMultithreadPlanForDependentOwnKernels) {
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
  auto option = CoverageOptions();
  option.thread_num = 2U;
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("29;"), std::string::npos);
  EXPECT_NE(text.find("FusionProducer"), std::string::npos);
  EXPECT_NE(text.find("FusionConsumer"), std::string::npos);
  EXPECT_NE(text.find("static constexpr size_t kWmtWorkerCount = "), std::string::npos);
  EXPECT_NE(text.find("MtRow{MtOp::kRunKernelImpl,"), std::string::npos);
}

TEST(ProgramCodegenCoverage, KeepsAnObservedFusionTailPublishedAndItsOutputGlobal) {
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
  program.chains.push_back({1U, 2U, ChainSourceKind::kKernelOutput});
  auto &second = program.main.kernels[1U];
  second.outputs = {{1U, "fused_tail_output", Om2ValueType::kInt32T}};
  second.code_builder = std::make_shared<FusionCoverageBuilder>(
      "    *chains_[1U].GetPointer<int32_t>() = chains_[0U].GetValue<int32_t>();\n    return kOk;\n");
  auto next = second;
  next.execution_node_name = "root_after_fusion";
  next.inputs = second.outputs;
  next.outputs.clear();
  next.code_builder = std::make_shared<FusionCoverageBuilder>(
      "    if (chains_[1U].GetValue<int32_t>() != 29) { return kFailed; }\n    return kOk;\n");
  auto observer = next;
  observer.execution_node_name = "cross_lane_observer";
  observer.kernel_type = "AllocMemHbm";
  observer.inputs.clear();
  observer.code_builder = std::make_shared<FusionCoverageBuilder>("    return kOk;\n");
  program.main.kernels.push_back(std::move(next));
  program.main.kernels.push_back(std::move(observer));
  for (const uint32_t kernel_index : {2U, 3U}) {
    ProgramStep step;
    step.kernel_index = kernel_index;
    program.main.regions[0U].steps.push_back(step);
  }
  program.main.kernel_dependencies.insert(program.main.kernel_dependencies.end(), {{1U, 2U}, {1U, 3U}});

  auto option = CoverageOptions();
  option.thread_num = 3U;
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("gert::Chain fused_chain_0{}"), std::string::npos);
  EXPECT_EQ(text.find("fused_chain_1"), std::string::npos);
  EXPECT_NE(text.find("MtRow{MtOp::kRunKernelImpl, 1073741824U, 0U, 2U}"), std::string::npos);
  EXPECT_NE(text.find("MtRow{MtOp::kRunKernelImpl, 2U, 0U, 0U}"), std::string::npos);
  EXPECT_NE(text.find("MtRow{MtOp::kWait, 2U, 2U, 3U}"), std::string::npos);
}

TEST(ProgramCodegenCoverage, EmitsSubmissionWaitOnlyForTheMultithreadPlan) {
  auto program = FusionProgram();
  program.main.kernels[0].kernel_type = "LaunchH2DCopy";
  program.main.kernels[0].outputs.clear();
  program.main.kernels[0].impl_type = KernelImplType::kRunFuncImpl;
  program.main.kernels[1].kernel_type = "FreeMemHbmHoldAddr";
  program.main.kernels[1].inputs.clear();
  program.main.kernels[1].impl_type = KernelImplType::kRunFuncImpl;
  program.main.restored_launch_free_edges = {{0U, 1U}};
  auto option = CoverageOptions();
  for (const size_t threads : {1U, 3U}) {
    SCOPED_TRACE(threads);
    option.thread_num = threads;
    ProgramBodyCodegenResult result;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, result), ge::SUCCESS);
    const auto text = GeneratedText(result);
    const auto use_wait = text.find(
        "GeOm2RunStaticWorkerPoolWithSubmissionWait(\n"
        "            worker_pool_, run_stream_, &RunMainWorkerEntry, "
        "&WaitForMainLaunchSubmissions, this)");
    EXPECT_EQ(use_wait != std::string::npos, threads == 3U);
    if (threads == 3U) {
      EXPECT_NE(text.find("MtRow{MtOp::kRunKernel, 0U, 0U, 1U}"), std::string::npos);
      EXPECT_NE(text.find("MtRow{MtOp::kRunKernel, 1U, 1U, 0U}"), std::string::npos);
      EXPECT_EQ(text.find("MtRow{MtOp::kWait,"), std::string::npos);
    }
  }
}

TEST(ProgramCodegenCoverage, EmitsBinaryBindingsAndOrdersRuntimeSlotsBySourceIndex) {
  auto program = ConstantProgram();
  program.chains = {
      {0U, 1U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kStream, 1},
      {1U, 2U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kStream, 0},
      {2U, 3U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kBinary, 0},
      {3U, 4U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kGeKernelBinary, 0}};
  program.binary_resource_keys = {{2U, "aicore\"binary"}, {3U, "ge_binary"}};
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("(const uint32_t[]){1U, 0U}"), std::string::npos);
  EXPECT_NE(text.find("{2U, \"aicore\\\"binary\", false}"), std::string::npos);
  EXPECT_NE(text.find("{3U, \"ge_binary\", true}"), std::string::npos);
  EXPECT_NE(text.find("#include \"graph/op_kernel_bin.h\""), std::string::npos);
}

TEST(ProgramCodegenCoverage, RejectsMissingOptionsCorruptResourcesAndMismatchedModelIo) {
  const std::vector<std::string ProgramBodyCodegenOption::*> fields = {
      &ProgramBodyCodegenOption::model_name, &ProgramBodyCodegenOption::interface_file_name,
      &ProgramBodyCodegenOption::source_file_name, &ProgramBodyCodegenOption::makefile_file_name};
  for (const auto field : fields) {
    auto option = CoverageOptions();
    (option.*field).clear();
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(ConstantProgram(), option, result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
  auto corrupt = ConstantProgram();
  corrupt.resources.buffer = {0U};
  auto mismatch = ConstantProgram();
  mismatch.chains[0].source_kind = ChainSourceKind::kModelOutput;
  mismatch.chains[0].source_index = 0;
  for (const auto &program : {corrupt, mismatch}) {
    ProgramBodyCodegenResult result;
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, PreservesCrossWorkerDependencyWaitsWithoutLocalizingChain) {
  auto option = CoverageOptions();
  option.thread_num = 4U;
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("MtRow{MtOp::kWait,"), std::string::npos);
  EXPECT_NE(text.find("MtRow{MtOp::kRunKernelImpl, 0U, 0U, 1U}"), std::string::npos);
  EXPECT_NE(text.find("MtRow{MtOp::kRunKernelImpl, 1U, 0U, 0U}"), std::string::npos);
  EXPECT_NE(text.find("struct alignas(64) AlignedWorkerProgress"), std::string::npos);
  EXPECT_NE(text.find("struct alignas(64) AlignedWorkerError"), std::string::npos);
  EXPECT_NE(text.find("std::array<AlignedWorkerProgress, 4U> worker_progress_"), std::string::npos);
  EXPECT_NE(text.find("AlignedWorkerError worker_error_"), std::string::npos);
  EXPECT_NE(text.find("if (step->c != 0U)"), std::string::npos);
  EXPECT_NE(text.find("worker_progress_[worker_lane].value.store(step->c, std::memory_order_release)"),
            std::string::npos);
  EXPECT_NE(text.find("if (spin <= 256U)"), std::string::npos);
  EXPECT_NE(text.find("asm volatile(\"yield\" ::: \"memory\");"), std::string::npos);
  EXPECT_NE(text.find("__builtin_ia32_pause();"), std::string::npos);
  EXPECT_NE(text.find("std::this_thread::yield();"), std::string::npos);
  EXPECT_NE(text.find("const aclError wait_error = worker_error_.value.load(std::memory_order_relaxed)"),
            std::string::npos);
  EXPECT_NE(text.find("const aclError prior_error = worker_error_.value.load(std::memory_order_relaxed)"),
            std::string::npos);
  EXPECT_EQ(text.find("gert::Chain fused_chain_0{};"), std::string::npos);
}

TEST(ProgramCodegenCoverage, EmitsOutputCreationAndRejectsMissingCodeBuilder) {
  auto program = FusionProgram();
  program.main.kernels[0].output_policy = OutputCreatePolicy::kCodegenImpl;
  program.main.kernels[1].output_policy = OutputCreatePolicy::kOutputsCreator;
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("OM2_ASSERT_SUCCESS(CreateCoverageOutput());"), std::string::npos);
  EXPECT_NE(text.find("OM2_ASSERT_SUCCESS(CreateContextOutput(kOm2Model.program.main[1U]));"), std::string::npos);
  EXPECT_EQ(text.find("gert::Chain fused_chain_0{};"), std::string::npos);
  program.main.kernels[0].code_builder.reset();
  EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_TRUE(result.artifacts.empty());
}

ProgramInfo IslandProgram() {
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
  program.chains.push_back({1U, 2U, ChainSourceKind::kConstant});
  const uint32_t selector = 0U;
  ExecConstPacker packer;
  EXPECT_EQ(packer.Add(1U, &selector, sizeof(selector), false), ge::GRAPH_SUCCESS);
  EXPECT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  ProgramStep step;
  step.kind = ProgramStepKind::kIf;
  step.if_info.selector_chain_index = 1U;
  step.if_info.selector_value_type = Om2ValueType::kUInt32T;
  IfProgramInfo::Branch first;
  first.selector_value = 0U;
  first.region_index = 1U;
  step.if_info.branches = {first};
  const auto steps = program.main.regions[0].steps;
  program.main.regions = {{0U, "root", {step}}, {1U, "branch", steps}};
  return program;
}

TEST(ProgramCodegenCoverage, GeneratesFusedIfIslandForSerialAndMultithreadExecution) {
  for (const auto threads : {1U, 2U}) {
    auto option = CoverageOptions();
    option.thread_num = threads;
    ProgramBodyCodegenResult result;
    auto program = IslandProgram();
    ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{threads}).Run(program), ge::SUCCESS);
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, result), ge::SUCCESS);
    const auto text = GeneratedText(result);
    EXPECT_NE(text.find("switch (chains_[1U].GetValue<uint32_t>())"), std::string::npos);
    EXPECT_NE(text.find("gert::Chain fused_chain_0{};"), std::string::npos);
    if (threads > 1U) {
      EXPECT_NE(text.find("MtRow{MtOp::kRunIsland,"), std::string::npos);
      EXPECT_NE(text.find("kernel_ret = RunMainStructuredIsland0();"), std::string::npos);
    }
  }
}

TEST(ProgramCodegenCoverage, RejectsInvalidSelectorAndDuplicateBranchLabels) {
  auto invalid_type = IslandProgram();
  invalid_type.main.regions[0].steps[0].if_info.selector_value_type = Om2ValueType::kInt64T;
  auto duplicate = IslandProgram();
  auto &branches = duplicate.main.regions[0].steps[0].if_info.branches;
  branches.push_back(branches.front());
  auto invalid_kernel = FusionProgram();
  invalid_kernel.main.regions[0].steps.resize(1U);
  invalid_kernel.main.regions[0].steps[0].kernel_index = 99U;
  for (const auto &program : {invalid_type, duplicate, invalid_kernel}) {
    ProgramBodyCodegenResult result;
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}
}  // namespace
}  // namespace om2
}  // namespace gert
