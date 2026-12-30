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
#include <numeric>
#include <algorithm>
#include <array>
#include <cstdlib>
#include "program_body_codegen_fixture.h"
#include "common/om2/dynamic_codegen/pass/program_optimizer.h"
#include "stub/gert_runtime_stub.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/special_kernel_rules.h"
#include "common/om2/om2_kernel_binary_utils.h"
#include "engine/aicore/launch_kernel/ai_core_launch_kernel.h"
#include "framework/common/taskdown_common.h"
#include "framework/common/gert_model_data_utils.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/op_kernel_bin.h"
#include "graph/utils/attr_utils.h"

namespace gert {
namespace om2 {
namespace {
using V = Om2ValueType;
using P = OutputCreatePolicy;
std::vector<uint32_t> ChainIndices(size_t count, uint32_t first) {
  std::vector<uint32_t> indices(count);
  std::iota(indices.begin(), indices.end(), first);
  return indices;
}

class Om2KernelCollectCoverageUT : public testing::Test {
 protected:
  ge::FastNode *Node(const char *type, const std::string &name = {}) {
    auto *node = graph_.AddNode(std::make_shared<ge::OpDesc>(name.empty() ? type : name, type));
    if (node != nullptr) {
      (void)ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), kComputeNodeIndex, 0);
    }
    return node;
  }

  void AppendAicpuKernel(ProgramInfo &program, const char *type, const std::vector<uint32_t> &inputs,
                         const std::vector<uint32_t> &outputs, const std::string &name = {}) {
    auto *node = Node(type, name);
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDescBarePtr(), "ops_json_path", ""));
    auto builder = KernelCodeBuilderFactory::GetInstance().Create(type);
    ASSERT_NE(builder, nullptr);
    std::vector<Chain> values(inputs.size());
    char node_type[] = "Add";
    if (inputs.size() > 1U) {
      values[0U].GetValue<ge::OpDesc *>() = node->GetOpDescBarePtr();
      values[1U].GetValue<char *>() = node_type;
    }
    KernelProgramInfo info;
    ASSERT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, values, {}), info), ge::GRAPH_SUCCESS);
    info.impl_type = builder->GetImplType();
    info.compute_node_index = kInvalidProgramIndex;
    info.code_builder = std::move(builder);
    ProgramStep step;
    step.kernel_index = static_cast<uint32_t>(program.main.kernels.size());
    program.main.regions[0U].steps.push_back(step);
    program.main.kernels.push_back(std::move(info));
  }

  void BuildRepeatedAicpuInitializers(ProgramInfo &program) {
    program = program_body_fixture::RegistryBindingProgram(false);
    program.main.kernels.clear();
    program.main.regions[0U].steps.clear();
    program.chains.resize(9U);
    for (uint32_t i = 1U; i < program.chains.size(); ++i) {
      program.chains[i] = {i, ChainSourceKind::kKernelOutput};
    }
    for (uint32_t i = 0U; i < 4U; ++i) {
      ASSERT_NO_FATAL_FAILURE(AppendAicpuKernel(program, "BuildCCArgsBinHandle", {0U, 1U, 2U, 3U},
                                                {1U + 2U * i, 2U + 2U * i}, "aicpu_cc_" + std::to_string(i)));
    }
    program.init = std::move(program.main);
    program.main = {};
    program.main.regions.resize(1U);
    program.main.root_region_index = 0U;
  }

 private:
  ge::ExecuteGraph graph_{"special_handlers"};
};

std::string RenderRuntimeCall(const CodegenKernelDesc &desc) {
  std::vector<std::string> chains;
  for (const auto id : desc.chains) {
    chains.push_back("chains_[" + std::to_string(id) + "U]");
  }
  return RenderKernelCall(desc, chains);
}

TEST_F(Om2KernelCollectCoverageUT, AicpuBinaryCodePassesEscapedPathAndCollectedIndicesToRuntime) {
  for (const auto *type : {"BuildCCArgsBinHandle", "BuildTfArgsBinHandle"}) {
    SCOPED_TRACE(type);
    auto *node = Node(type);
    ASSERT_NE(node, nullptr);
    const bool cc = std::string(type) == "BuildCCArgsBinHandle";
    const auto inputs = ChainIndices(cc ? 4U : 2U, 11U);
    const auto outputs = ChainIndices(cc ? 2U : 1U, 101U);
    std::vector<Chain> values(inputs.size());
    values[0U].GetValue<ge::OpDesc *>() = node->GetOpDescBarePtr();
    char node_type[] = "Add";
    values[1U].GetValue<char *>() = node_type;
    const std::string path = "dir\\file\"\n\r\t.json";
    ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDescBarePtr(), "ops_json_path", path));
    auto builder = KernelCodeBuilderFactory::GetInstance().Create(type);
    ASSERT_NE(builder, nullptr);
    CodegenKernelDesc spec;
    EXPECT_EQ(builder->DescribeKernel(spec), ge::GRAPH_PARAM_INVALID);
    const std::vector<uint32_t> restored_indices;
    KernelCollectContext context(*node, inputs, outputs, values, restored_indices);
    KernelProgramInfo info;
    ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
    ASSERT_EQ(builder->DescribeKernel(spec), ge::GRAPH_SUCCESS);
    EXPECT_EQ(builder->GetImplType(), KernelImplType::kCodegenImpl);
    EXPECT_EQ(builder->GetRestoreConstInputIndices(), ChainIndices(inputs.size(), 0U));
    EXPECT_EQ(spec.helper, "LoadAicpuBinFile");
    EXPECT_EQ(spec.return_policy, KernelReturnPolicy::kForward);
    EXPECT_EQ(spec.chains, outputs);
    ASSERT_EQ(spec.const_args.size(), 1U);
    EXPECT_EQ(std::get<std::string>(spec.const_args[0U]), path);
    const auto function = RenderRuntimeCall(spec);
    const std::string quoted = R"code("dir\\file\"\n\r\t.json")code";
    EXPECT_NE(function.find("return EncodeBoundOpStatus(LoadAicpuBinFile(self->runtime_, chains_[101U], " +
                            (cc ? std::string("chains_[102U], ") : std::string{}) + quoted + "));"),
              std::string::npos);
    EXPECT_GT(spec.requirements.size, 0U);
    EXPECT_EQ(info.output_policy, P::kGraphBound);
  }
}

TEST_F(Om2KernelCollectCoverageUT, ReleaseCustomBinaryUsesItsCollectedLeaseChain) {
  auto *node = Node("ReleaseCustAicpuBinHandle");
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("ReleaseCustAicpuBinHandle");
  ASSERT_NE(builder, nullptr);
  CodegenKernelDesc spec;
  EXPECT_EQ(builder->DescribeKernel(spec), ge::GRAPH_PARAM_INVALID);
  const std::vector<uint32_t> inputs{39U}, outputs;
  const std::vector<Chain> input_chains;
  const std::vector<uint32_t> restored_indices;
  KernelCollectContext context(*node, inputs, outputs, input_chains, restored_indices);
  KernelProgramInfo info;
  ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
  EXPECT_EQ(builder->GetImplType(), KernelImplType::kCodegenImpl);
  ASSERT_EQ(builder->DescribeKernel(spec), ge::GRAPH_SUCCESS);
  EXPECT_EQ(spec.helper, "ReleaseCustAicpuBin");
  EXPECT_EQ(spec.return_policy, KernelReturnPolicy::kForward);
  EXPECT_EQ(spec.chains, inputs);
  EXPECT_NE(RenderRuntimeCall(spec).find("return EncodeBoundOpStatus(ReleaseCustAicpuBin(chains_[39U]));"),
            std::string::npos);
}

TEST_F(Om2KernelCollectCoverageUT, RejectsIncorrectAicpuOutputCountsBeforeAccessingChains) {
  for (const auto *type : {"BuildCCArgsBinHandle", "BuildTfArgsBinHandle", "ReleaseCustAicpuBinHandle"}) {
    SCOPED_TRACE(type);
    auto *node = Node(type);
    ASSERT_NE(node, nullptr);
    auto builder = KernelCodeBuilderFactory::GetInstance().Create(type);
    ASSERT_NE(builder, nullptr);
    const bool cc = std::string(type) == "BuildCCArgsBinHandle";
    const bool release = std::string(type) == "ReleaseCustAicpuBinHandle";
    const auto inputs = ChainIndices(release ? 1U : (cc ? 4U : 2U), 11U);
    const auto outputs = ChainIndices(release ? 0U : (cc ? 2U : 1U), 101U);
    const auto incorrect = ChainIndices(cc || release ? 1U : 0U, 101U);
    std::vector<Chain> values(inputs.size());
    char node_type[] = "Add";
    if (!release) {
      values[0U].GetValue<ge::OpDesc *>() = node->GetOpDescBarePtr();
      values[1U].GetValue<char *>() = node_type;
    }
    if (cc) {
      values[2U].GetValue<uint32_t>() = 0U;
    }
    KernelProgramInfo valid, malformed;
    ASSERT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, values, {}), valid), ge::GRAPH_SUCCESS);
    EXPECT_NE(builder->Collect(KernelCollectContext(*node, inputs, incorrect, values, {}), malformed),
              ge::GRAPH_SUCCESS);
    EXPECT_TRUE(malformed.outputs.empty());
  }
}

TEST_F(Om2KernelCollectCoverageUT, CopyFlowCreatorsUseCollectedCountAndOutputChains) {
  struct Stage {
    const char *type;
    size_t input_count;
    size_t output_count;
    const char *initializer;
    bool per_output;
    size_t chain;
    size_t argument;
    P policy;
  };
  const std::vector<Stage> stages = {
      {"CalcCopyFlowAllocSizes", 10U, 1U, "InitCopyFlowSizesOutput", false, 101U, 2U, P::kCodegenImpl},
      {"PrepareCopyFlowResult", 12U, 2U, "InitCopyFlowTensorOutput", true, 0U, 0U, P::kCodegenImpl},
      {"AllocCopyFlowHbm", 2U, 1U, "InitCopyFlowAllocOutput", false, 101U, 2U, P::kCodegenImpl}};
  for (const auto &stage : stages) {
    SCOPED_TRACE(stage.type);
    auto *node = Node(stage.type);
    ASSERT_NE(node, nullptr);
    auto builder = KernelCodeBuilderFactory::GetInstance().Create(stage.type);
    ASSERT_NE(builder, nullptr);
    auto inputs = ChainIndices(stage.input_count, 11U);
    const auto outputs = ChainIndices(stage.output_count, 101U);
    const std::vector<Chain> input_chains;
    const std::vector<uint32_t> restored_indices;
    KernelCollectContext context(*node, inputs, outputs, input_chains, restored_indices);
    KernelProgramInfo missing, info;
    EXPECT_EQ(builder->GetOutputInitSpec().initializer, nullptr);
    EXPECT_NE(builder->Collect(context, missing), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "copy_flow_count", 2));
    ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
    EXPECT_EQ(info.output_policy, stage.policy);
    ASSERT_EQ(info.inputs.size(), stage.input_count);
    EXPECT_EQ(info.inputs.back().value_type,
              stage.input_count == 2U ? V::kTypedContinuousVectorSizeTPtr : V::kGeDataType);
    const auto spec = builder->GetOutputInitSpec();
    ASSERT_NE(spec.initializer, nullptr);
    EXPECT_EQ(spec.initializer->symbol, stage.initializer);
    EXPECT_EQ(spec.initializer->per_output, stage.per_output);
    EXPECT_EQ(spec.chain_index, stage.chain);
    EXPECT_EQ(spec.argument, stage.argument);
    ASSERT_EQ(info.outputs.size(), outputs.size());
    for (size_t i = 0U; i < outputs.size(); ++i) {
      EXPECT_EQ(info.outputs[i].chain_index, outputs[i]);
    }
    inputs.pop_back();
    KernelProgramInfo malformed;
    EXPECT_NE(builder->Collect(context, malformed), ge::GRAPH_SUCCESS);
  }
}

TEST_F(Om2KernelCollectCoverageUT, GatherShapesCreatorUsesIntegerWidthAndHostPlacement) {
  for (const auto dtype : {ge::DT_INT32, ge::DT_INT64}) {
    auto *node = Node("GatherShapesKernel");
    ASSERT_NE(node, nullptr);
    node->GetOpDescBarePtr()->SetStreamId(9);
    ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "dtype", dtype));
    auto builder = KernelCodeBuilderFactory::GetInstance().Create("GatherShapesKernel");
    ASSERT_NE(builder, nullptr);
    const std::vector<uint32_t> inputs{11U, 12U}, outputs{101U};
    const std::vector<Chain> input_chains;
    const std::vector<uint32_t> restored_indices;
    KernelCollectContext context(*node, inputs, outputs, input_chains, restored_indices);
    EXPECT_EQ(builder->GetOutputInitSpec().initializer, nullptr);
    KernelProgramInfo info;
    ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
    EXPECT_TRUE(info.require_compute_node_info);
    const auto spec = builder->GetOutputInitSpec();
    const size_t bytes = Shape::kMaxDimNum * (dtype == ge::DT_INT32 ? sizeof(int32_t) : sizeof(int64_t));
    ASSERT_NE(spec.initializer, nullptr);
    EXPECT_EQ(spec.initializer->symbol, "InitGatherShapesOutput");
    EXPECT_FALSE(spec.initializer->per_output);
    EXPECT_EQ(spec.chain_index, 101U);
    EXPECT_EQ(spec.argument, bytes);
    ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "dtype", ge::DT_FLOAT));
    KernelProgramInfo invalid;
    EXPECT_NE(builder->Collect(context, invalid), ge::GRAPH_SUCCESS);
  }
}

TEST_F(Om2KernelCollectCoverageUT, CustomAicpuBinaryCodeUsesContentKeyAndDedicatedLeaseSlot) {
  auto *node = Node("BuildCCArgsBinHandle");
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("BuildCCArgsBinHandle");
  ASSERT_NE(builder, nullptr);
  const std::vector<uint32_t> inputs{11U, 12U, 13U, 14U}, outputs{101U, 102U};
  std::vector<Chain> values(4U);
  values[0U].GetValue<ge::OpDesc *>() = node->GetOpDescBarePtr();
  char node_type[] = "CustomAdd";
  char so_name[] = "libcustom.so";
  values[1U].GetValue<char *>() = node_type;
  values[2U].GetValue<uint32_t>() = static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
  values[3U].GetValue<char *>() = so_name;
  const std::vector<uint32_t> restored_indices;
  KernelCollectContext context(*node, inputs, outputs, values, restored_indices);
  KernelProgramInfo missing;
  EXPECT_NE(builder->Collect(context, missing), ge::GRAPH_SUCCESS);
  auto binary = std::make_shared<ge::OpKernelBin>(so_name, std::vector<char>{'E', 'L', 'F', '\0', 'X'});
  node->GetOpDescBarePtr()->SetExtAttr(ge::OP_EXTATTR_CUSTAICPU_KERNEL, binary);
  KernelProgramInfo info;
  ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
  CodegenKernelDesc spec;
  ASSERT_EQ(builder->DescribeKernel(spec), ge::GRAPH_SUCCESS);
  const auto key = GetKernelBinaryKey(binary->GetBinData(), binary->GetBinDataSize());
  EXPECT_EQ(spec.helper, "LoadCustAicpuBin");
  EXPECT_EQ(spec.return_policy, KernelReturnPolicy::kForward);
  EXPECT_EQ(spec.chains, (std::vector<uint32_t>{101U, 102U}));
  ASSERT_EQ(spec.const_args.size(), 1U);
  EXPECT_EQ(std::get<std::string>(spec.const_args[0U]), key);
  EXPECT_NE(RenderRuntimeCall(spec).find(
                "return EncodeBoundOpStatus(LoadCustAicpuBin(self->runtime_, chains_[101U], chains_[102U], \"" + key +
                "\"));"),
            std::string::npos);
}

void CheckAicpuEmptyPathSources(const ProgramBodyCodegenResult &generated, const ProgramBodyCodegenOption &option) {
  std::string model;
  size_t checked_sources = 0U;
  for (const auto &artifact : generated.artifacts) {
    ASSERT_NE(artifact.data, nullptr);
    ASSERT_GT(artifact.data_size, 0U);
    const std::string source(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
    const std::string file_name = GertGetStr(artifact.file_name);
    if (file_name == option.source_file_name || file_name == "runtime/om2_dyn_runtime.cc" ||
        file_name == "runtime/om2_dyn_runtime_init.h") {
      ++checked_sources;
      EXPECT_EQ(source.find("#include \"runtime/kernel/om2_dyn_aicpu.h\"") != std::string::npos,
                file_name == "runtime/om2_dyn_runtime_init.h");
      EXPECT_EQ(source.find("Call_main_"), std::string::npos);
    }
    if (file_name == option.source_file_name) {
      model = source;
    }
  }
  EXPECT_EQ(checked_sources, 3U);
  EXPECT_EQ(model.find("main_fused_"), std::string::npos);
  EXPECT_NE(model.find("LoadAicpuBinFile(self->runtime_, (*binding[2U].chain), (*binding[3U].chain), \"\")"),
            std::string::npos);
  EXPECT_NE(model.find("LoadAicpuBinFile(self->runtime_, (*binding[2U].chain), \"\")"), std::string::npos);
  EXPECT_NE(model.find("ReleaseCustAicpuBin((*binding[2U].chain))"), std::string::npos);
  EXPECT_NE(model.find("static ge::graphStatus Exec_ReleaseCustAicpuBinHandle("), std::string::npos);
  EXPECT_EQ(model.find("SharedThunk"), std::string::npos);
}

ge::Status CompileAicpuEmptyPathSo(const ProgramBodyCodegenResult &generated, const ProgramBodyCodegenOption &option,
                                   GertModelDataFile &so) {
  // Compiler subprocesses retain strict sanitizer settings; restore before model Load/Run.
  const auto compiler_options = [](const char *name) {
    const auto *value = std::getenv(name);
    return (value == nullptr ? std::string{} : std::string(value) + ":") + "detect_leaks=0";
  };
  const auto asan_options = compiler_options("ASAN_OPTIONS");
  const auto lsan_options = compiler_options("LSAN_OPTIONS");
  ge::om2_test::ScopedEnvVar asan("ASAN_OPTIONS", asan_options.c_str());
  ge::om2_test::ScopedEnvVar lsan("LSAN_OPTIONS", lsan_options.c_str());
  return ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so,
                                               false);
}

TEST_F(Om2KernelCollectCoverageUT, AicpuEmptyFilePathsCompileAcrossTusAndTraceNamesAsDataOnce) {
  // slow_test_limit = 10000
  // Compiles a real dual-TU SO before checking model execution and Trace.
  const auto graph_options = ge::GetThreadLocalContext().GetAllGraphOptions();
  GertRuntimeStub runtime;
  runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
  auto program = program_body_fixture::RegistryBindingProgram(false);
  program.main.kernels.clear();
  program.main.regions[0U].steps.clear();
  program.chains.resize(4U);
  for (uint32_t i = 1U; i < program.chains.size(); ++i) {
    program.chains[i] = {i, ChainSourceKind::kKernelOutput};
  }
  ASSERT_NO_FATAL_FAILURE(AppendAicpuKernel(program, "BuildCCArgsBinHandle", {0U, 1U, 2U, 3U}, {1U, 2U}));
  ASSERT_NO_FATAL_FAILURE(AppendAicpuKernel(program, "BuildTfArgsBinHandle", {0U, 1U}, {3U}));
  ASSERT_NO_FATAL_FAILURE(AppendAicpuKernel(program, "ReleaseCustAicpuBinHandle", {2U}, {}));
  const std::string name = "aicpu %s %n \"quoted\" \\";
  program.main.kernels[0U].execution_node_name = name;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ProgramBodyCodegenOption option;
  option.model_name = "aicpu_empty_path";
  option.source_file_name = "aicpu_empty_path.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(CheckAicpuEmptyPathSources(generated, option));
  GertModelDataFile so;
  ASSERT_EQ(CompileAicpuEmptyPathSo(generated, option, so), ge::SUCCESS);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<uintptr_t, 1U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  runtime.GetSlogStub().Clear();
  ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  const auto logs = runtime.GetSlogStub().GetLogs(DLOG_DEBUG);
  EXPECT_EQ(std::count_if(logs.begin(), logs.end(),
                          [&](const auto &log) {
                            return log.content.find("[KernelTrace][End]") != std::string::npos &&
                                   log.content.find("[aicpu %s %n \"quoted\" \\x5c]") != std::string::npos;
                          }),
            1);
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  EXPECT_EQ(ge::GetThreadLocalContext().GetAllGraphOptions(), graph_options);
}

TEST_F(Om2KernelCollectCoverageUT, RepeatedAicpuNodesShareOneBodyAndExecuteEveryBinding) {
  // slow_test_limit = 10000
  GertRuntimeStub runtime;
  runtime.GetSlogStub().SetLevel(DLOG_DEBUG);
  ProgramInfo program;
  ASSERT_NO_FATAL_FAILURE(BuildRepeatedAicpuInitializers(program));
  ProgramBodyCodegenOption option;
  option.model_name = "aicpu_shared_bindings";
  option.source_file_name = option.model_name + ".cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  const auto file = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [&](const auto &artifact) {
    return option.source_file_name == GertGetStr(artifact.file_name);
  });
  ASSERT_NE(file, generated.artifacts.end());
  const std::string source(reinterpret_cast<const char *>(file->data.get()), file->data_size);
  EXPECT_NE(source.find("static ge::graphStatus Exec_BuildCCArgsBinHandle("), std::string::npos);
  EXPECT_EQ(source.find("static ge::graphStatus Exec_BuildCCArgsBinHandle_1("), std::string::npos);
  EXPECT_NE(source.find("std::array<ExecCallDef, 4U>"), std::string::npos);
  EXPECT_EQ(source.find("Call_init_"), std::string::npos);
  GertModelDataFile so;
  ASSERT_EQ(CompileAicpuEmptyPathSo(generated, option, so), ge::SUCCESS);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  std::array<uintptr_t, 1U> events{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  runtime.GetSlogStub().Clear();
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  const auto logs = runtime.GetSlogStub().GetLogs(DLOG_DEBUG);
  for (uint32_t i = 0U; i < 4U; ++i) {
    const auto name = "[aicpu_cc_" + std::to_string(i) + "]";
    EXPECT_EQ(std::count_if(logs.begin(), logs.end(),
                            [&](const auto &log) {
                              return log.content.find("[KernelTrace][End]") != std::string::npos &&
                                     log.content.find(name) != std::string::npos;
                            }),
              1);
  }
  ASSERT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(Om2KernelCollectCoverageUT, CompilerSanitizerOptionsRestoreWhenRealCompilationFails) {
  // slow_test_limit = 15000
  ProgramBodyCodegenOption option;
  option.model_name = "compiler_scope_failure";
  option.source_file_name = "compiler_scope_failure.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program_body_fixture::RegistryBindingProgram(false), option, generated),
            ge::SUCCESS);
  const auto source = std::find_if(generated.artifacts.begin(), generated.artifacts.end(), [&option](const auto &file) {
    return option.source_file_name == GertGetStr(file.file_name);
  });
  ASSERT_NE(source, generated.artifacts.end());
  constexpr char invalid[] = "#error OM2_EXPECTED_COMPILER_SCOPE_ERROR\n";
  source->data = GertMakeFileData(invalid, sizeof(invalid) - 1U);
  source->data_size = sizeof(invalid) - 1U;
  ge::om2_test::ScopedEnvVar jobs("MAKEFLAGS", "-j1");
  for (const bool configured : {true, false}) {
    SCOPED_TRACE(configured);
    ge::om2_test::ScopedEnvVar asan("ASAN_OPTIONS", "halt_on_error=1:detect_leaks=1");
    ge::om2_test::ScopedEnvVar lsan("LSAN_OPTIONS", "exitcode=23:detect_leaks=1");
    if (!configured) {
      ASSERT_EQ(unsetenv("ASAN_OPTIONS"), 0);
      ASSERT_EQ(unsetenv("LSAN_OPTIONS"), 0);
    }
    GertModelDataFile so;
    testing::internal::CaptureStderr();
    const auto status = CompileAicpuEmptyPathSo(generated, option, so);
    const auto diagnostics = testing::internal::GetCapturedStderr();
    EXPECT_NE(status, ge::SUCCESS);
    EXPECT_NE(diagnostics.find("OM2_EXPECTED_COMPILER_SCOPE_ERROR"), std::string::npos) << diagnostics;
    if (configured) {
      EXPECT_STREQ(std::getenv("ASAN_OPTIONS"), "halt_on_error=1:detect_leaks=1");
      EXPECT_STREQ(std::getenv("LSAN_OPTIONS"), "exitcode=23:detect_leaks=1");
    } else {
      EXPECT_EQ(std::getenv("ASAN_OPTIONS"), nullptr);
      EXPECT_EQ(std::getenv("LSAN_OPTIONS"), nullptr);
    }
  }
}

TEST_F(Om2KernelCollectCoverageUT, SessionBindingAndShapeSelectorKeepLoadAndRunContractsDistinct) {
  auto *node = Node("GetSessionId");
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("GetSessionId");
  ASSERT_NE(builder, nullptr);
  const std::vector<uint32_t> inputs{11U}, outputs{101U};
  const std::vector<Chain> input_chains;
  const std::vector<uint32_t> restored_indices;
  KernelCollectContext context(*node, inputs, outputs, input_chains, restored_indices);
  KernelProgramInfo info;
  ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
  EXPECT_EQ(builder->GetImplType(), KernelImplType::kEmptyImpl);
  EXPECT_TRUE(info.inputs.empty());
  EXPECT_TRUE(info.outputs.empty());
  ASSERT_EQ(info.chain_updates.size(), 1U);
  const auto &update = info.chain_updates.front();
  EXPECT_EQ(update.chain_index, 101U);
  EXPECT_EQ(update.source_kind, ChainSourceKind::kSessionId);
  EXPECT_EQ(update.binding_phase, ChainBindingPhase::kLoad);
  const auto *binding = FindSpecialFeedBinding("GetSessionId", 0U);
  ASSERT_NE(binding, nullptr);
  EXPECT_EQ(binding->kind, ChainBindingKind::kRtSession);
}

TEST_F(Om2KernelCollectCoverageUT, OrdinaryKernelsHaveNoBuiltinHandlerOrBuilder) {
  for (const auto *type : {"RankKernel", "CreateNotifies", "CopyFlowLaunch", "BuildTensor", "ExecuteCustomOp",
                           "DavinciModelCreate", "AicpuHostExecFunc", "LaunchKernelV2"}) {
    SCOPED_TRACE(type);
    EXPECT_EQ(KernelCodeBuilderFactory::GetInstance().Create(type), nullptr);
  }
}
}  // namespace
}  // namespace om2
}  // namespace gert
