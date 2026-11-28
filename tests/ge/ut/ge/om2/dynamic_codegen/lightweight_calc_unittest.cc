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
#include <limits>

#include "common/om2/dynamic_codegen/info_collect/execution_plan_collector.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exe_graph/lowering/shape_utils.h"
#include "exe_graph/runtime/storage_shape.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/fast_node_utils.h"
#include "program_body_codegen_fixture.h"
#include "register/kernel_registry.h"
#include "stage/stage_splitter.h"

namespace gert {
namespace om2 {
namespace {
using LightweightCalcUT = ge::om2_test::DynamicPackageTest;

void CollectCalc(ge::ExecuteGraph &graph, const char *type, const std::vector<uint32_t> &inputs, uint32_t output,
                 bool constant, ge::DataType dtype, KernelProgramInfo &kernel) {
  auto *node = graph.AddNode(std::make_shared<ge::OpDesc>(type, type));
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create(type);
  ASSERT_NE(builder, nullptr);
  EXPECT_EQ(builder->GetRestoreConstInputIndices(), (std::vector<uint32_t>{0U}));
  EXPECT_TRUE(builder->IsConstInputOptional(0U));
  EXPECT_FALSE(builder->IsConstInputOptional(1U));
  const std::vector<uint32_t> outputs{output};
  const std::vector<uint32_t> restored = constant ? std::vector<uint32_t>{0U} : std::vector<uint32_t>{};
  std::vector<Chain> input_values(2U);
  input_values[0U].GetValue<ge::DataType>() = dtype;
  const std::vector<Chain> output_values;
  const KernelCollectContext context{*node, inputs, outputs, input_values, output_values, restored};
  ASSERT_EQ(builder->Collect(context, kernel), ge::GRAPH_SUCCESS);
  EXPECT_FALSE(kernel.require_compute_node_info);
  EXPECT_EQ(kernel.output_policy, OutputCreatePolicy::kGraphBound);
  EXPECT_EQ(kernel.inputs[0U].value_type, Om2ValueType::kGeDataType);
  EXPECT_EQ(kernel.outputs[0U].value_type, Om2ValueType::kUInt64T);
  kernel.impl_type = builder->GetImplType();
  ASSERT_EQ(kernel.impl_type, KernelImplType::kCodegenImpl);
  kernel.code_builder = std::move(builder);
}

TEST_F(LightweightCalcUT, ChoosesShiftOnlyForRestoredWhitelistedDtypes) {
  struct Case {
    ge::DataType dtype;
    bool constant;
    uint32_t shift;
  };
  const auto generic = std::numeric_limits<uint32_t>::max();
  const Case cases[] = {
      {ge::DT_UINT8, true, 0U},       {ge::DT_BF16, true, 1U},       {ge::DT_FLOAT, true, 2U},
      {ge::DT_COMPLEX64, true, 3U},   {ge::DT_COMPLEX128, true, 4U}, {ge::DT_STRING_REF, true, generic},
      {ge::DT_STRING, true, generic}, {ge::DT_INT4, true, generic},  {ge::DT_FLOAT, false, generic}};
  for (const auto &item : cases) {
    SCOPED_TRACE(static_cast<int32_t>(item.dtype));
    ge::ExecuteGraph graph("calc_codegen");
    KernelProgramInfo kernel;
    ASSERT_NO_FATAL_FAILURE(
        CollectCalc(graph, "CalcTensorSizeFromShape", {1U, 2U}, 3U, item.constant, item.dtype, kernel));
    EXPECT_EQ(kernel.inputs[1U].value_type, Om2ValueType::kGertShapePtr);
    std::string code;
    ASSERT_EQ(kernel.code_builder->GenerateKernelCode("Calculate", code), ge::GRAPH_SUCCESS);
    EXPECT_NE(code.find("RunCalcOm2TensorSize<" + std::to_string(item.shift) + "U, true>"), std::string::npos);
    EXPECT_NE(code.find("chains_[2U].GetPointer<gert::Shape>()"), std::string::npos);
    EXPECT_NE(code.find("tensor_padding_size_, *chains_[3U].GetPointer<uint64_t>()"), std::string::npos);
    const std::string dtype_chain = "chains_[1U].GetValue<ge::DataType>()";
    if (item.constant) {
      EXPECT_EQ(code.find(dtype_chain), std::string::npos);
      EXPECT_NE(code.find("static_cast<ge::DataType>(" + std::to_string(static_cast<int32_t>(item.dtype)) + ")"),
                std::string::npos);
    } else {
      EXPECT_NE(code.find(dtype_chain), std::string::npos);
    }
  }
}

void BuildCalcCollectorGraph(ge::ExecuteGraph &graph, bool fold_dtype) {
  auto calc_desc = std::make_shared<ge::OpDesc>("calc_size", "CalcTensorSizeFromShape");
  ASSERT_EQ(calc_desc->AddInputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
  ASSERT_EQ(calc_desc->AddInputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
  ASSERT_EQ(calc_desc->AddOutputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
  ASSERT_TRUE(ge::AttrUtils::SetStr(calc_desc, attr::kStage, attr::kStageMain));
  auto *calc = graph.AddNode(calc_desc);
  ASSERT_NE(calc, nullptr);

  auto dtype_desc = std::make_shared<ge::OpDesc>("dtype", fold_dtype ? "Const" : "Data");
  ASSERT_EQ(dtype_desc->AddOutputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
  if (fold_dtype) {
    const ge::DataType dtype = ge::DT_FLOAT;
    ASSERT_TRUE(ge::AttrUtils::SetZeroCopyBytes(
        dtype_desc, kConstValue, ge::Buffer::CopyFrom(reinterpret_cast<const uint8_t *>(&dtype), sizeof(dtype))));
  } else {
    ASSERT_TRUE(ge::AttrUtils::SetInt(dtype_desc, kFeedIndex, 0));
  }
  auto *dtype_node = graph.AddNode(dtype_desc);
  ASSERT_NE(dtype_node, nullptr);
  ASSERT_NE(graph.AddEdge(dtype_node, 0, calc, 0), nullptr);

  auto shape_desc = std::make_shared<ge::OpDesc>("shape", "Data");
  ASSERT_EQ(shape_desc->AddOutputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
  ASSERT_TRUE(ge::AttrUtils::SetInt(shape_desc, kFeedIndex, fold_dtype ? 0 : 1));
  auto *shape = graph.AddNode(shape_desc);
  ASSERT_NE(shape, nullptr);
  ASSERT_NE(graph.AddEdge(shape, 0, calc, 1), nullptr);
}

TEST_F(LightweightCalcUT, CollectorFoldsConstDtypeAndPreservesRuntimeDtype) {
  for (const bool fold_dtype : {false, true}) {
    SCOPED_TRACE(fold_dtype);
    ge::ExecuteGraph graph("calc_collector");
    ASSERT_NO_FATAL_FAILURE(BuildCalcCollectorGraph(graph, fold_dtype));

    ge::StagePlan plan;
    ASSERT_EQ(ge::StageAnalyzer(graph).Analyze(plan), ge::GRAPH_SUCCESS);
    ASSERT_EQ(ge::StageSplitter(graph).Split(plan, {}), ge::GRAPH_SUCCESS);
    ASSERT_EQ(graph.TopologicalSorting(), ge::GRAPH_SUCCESS);
    ChainNormalizer normalizer;
    std::vector<ChainInfo> chains;
    ASSERT_EQ(normalizer.Normalize(graph, chains), ge::GRAPH_SUCCESS);
    auto *main_node = ge::ExecuteGraphUtils::FindFirstNodeMatchType(&graph, "Main");
    ASSERT_NE(main_node, nullptr);
    auto *main = ge::FastNodeUtils::GetSubgraphFromNode(main_node, 0U);
    ASSERT_NE(main, nullptr);
    ProgramBlock block;
    ASSERT_EQ(ExecutionPlanCollector().Collect(*main, normalizer, ProgramPlanType::kSequential, block),
              ge::GRAPH_SUCCESS);
    ASSERT_EQ(block.kernels.size(), 1U);
    const auto &calc_info = block.kernels.front();
    ASSERT_EQ(calc_info.kernel_type, "CalcTensorSizeFromShape");
    ASSERT_EQ(calc_info.inputs.size(), 2U);
    const uint32_t dtype_chain = calc_info.inputs.front().chain_index;
    const auto expected = fold_dtype ? std::vector<uint32_t>{dtype_chain} : std::vector<uint32_t>{};
    EXPECT_EQ(calc_info.compile_time_const_chain_indices, expected);
    std::string code;
    ASSERT_NE(calc_info.code_builder, nullptr);
    ASSERT_EQ(calc_info.code_builder->GenerateKernelCode("Calculate", code), ge::GRAPH_SUCCESS);
    const auto dtype_read = "chains_[" + std::to_string(dtype_chain) + "U].GetValue<ge::DataType>()";
    EXPECT_EQ(code.find(dtype_read) == std::string::npos, fold_dtype);
  }
}

class CalcIoProbe final : public KernelCodeBuilder {
 public:
  explicit CalcIoProbe(bool bind_inputs) : bind_inputs_(bind_inputs) {}

  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }

  ge::graphStatus GenerateKernelCode(const std::string &symbol, std::string &code) const override {
    code = "  aclError " + symbol + R"(() {
    const auto *io = chains_[0U].GetValue<void **>();
)";
    if (bind_inputs_) {
      code += R"(    chains_[1U].GetValue<ge::DataType>() = *static_cast<const ge::DataType *>(io[0U]);
    chains_[2U].Set(io[1U], nullptr);
    chains_[3U].Set(io[2U], nullptr);
)";
    } else {
      code += R"(    auto *result = static_cast<uint64_t *>(io[3U]);
    result[0U] = chains_[4U].GetValue<uint64_t>();
    result[1U] = chains_[5U].GetValue<uint64_t>();
    result[2U] = chains_[6U].GetValue<uint64_t>();
)";
    }
    code += "    return kOk;\n  }\n";
    return ge::GRAPH_SUCCESS;
  }

 private:
  bool bind_inputs_;
};

class CalcSizeOverflowProbe final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }

  ge::graphStatus GenerateKernelCode(const std::string &symbol, std::string &code) const override {
    code = "  aclError " + symbol + R"(() {
    constexpr auto max_size = std::numeric_limits<uint64_t>::max();
    uint64_t output = 73U;
    if ((PublishOm2TensorSize<true>(max_size, 0U, output) == kOk) || (output != 73U) ||
        (PublishOm2TensorSize<true>(1U, max_size, output) == kOk) || (output != 73U)) {
      return kFailed;
    }
    return kOk;
  }
)";
    return ge::GRAPH_SUCCESS;
  }
};

constexpr const char *kPaddingProbeKernel = "CalcTensorSizeFromShape";

ge::graphStatus ReportCustomCalcPadding(KernelContext *context) {
  const auto *shape = context->GetInputPointer<Shape>(1U);
  auto *output = context->GetOutputPointer<uint64_t>(0U);
  if ((context->GetInputValue<ge::DataType>(0U) != ge::DT_UINT8) || (shape == nullptr) ||
      (shape->GetShapeSize() != 1) || (output == nullptr)) {
    return ge::GRAPH_PARAM_INVALID;
  }
  *output = 128U;
  return ge::GRAPH_SUCCESS;
}

class ScopedCalcPaddingProbe {
 public:
  explicit ScopedCalcPaddingProbe(const KernelRegistry::KernelInfo &original) : original_(original) {
    auto replacement = original;
    replacement.func.run_func = ReportCustomCalcPadding;
    KernelRegistry::GetInstance().RegisterKernel(kPaddingProbeKernel, replacement);
  }

  ~ScopedCalcPaddingProbe() {
    KernelRegistry::GetInstance().RegisterKernel(kPaddingProbeKernel, original_);
  }

 private:
  const KernelRegistry::KernelInfo original_;
};

void AppendKernel(ProgramBlock &block, KernelProgramInfo kernel) {
  ProgramStep step;
  step.kernel_index = block.kernels.size();
  block.regions[0U].steps.push_back(step);
  block.kernels.push_back(std::move(kernel));
}

void AppendCalcIoProbe(ProgramBlock &block, const bool bind_inputs) {
  KernelProgramInfo kernel;
  kernel.execution_node_name = bind_inputs ? "calc_inputs" : "calc_outputs";
  kernel.kernel_type = "Om2CalcIoProbe";
  kernel.impl_type = KernelImplType::kCodegenImpl;
  kernel.code_builder = std::make_shared<CalcIoProbe>(bind_inputs);
  AppendKernel(block, std::move(kernel));
}

void PrepareCalcProgram(ProgramInfo &program) {
  program.init = {};
  program.deinit = {};
  program.main.kernels.clear();
  program.main.regions[0U].steps.clear();
  program.chains.resize(7U);
  for (uint32_t i = 1U; i < program.chains.size(); ++i) {
    program.chains[i] = {};
    program.chains[i].index = i;
    program.chains[i].symbol = i + 1U;
    program.chains[i].source_kind = ChainSourceKind::kKernelOutput;
  }
  ge::ExecuteGraph graph("calc_so");
  AppendCalcIoProbe(program.main, true);
  KernelProgramInfo plain;
  ASSERT_NO_FATAL_FAILURE(CollectCalc(graph, "CalcTensorSizeFromShape", {1U, 2U}, 4U, true, ge::DT_FLOAT, plain));
  AppendKernel(program.main, std::move(plain));
  KernelProgramInfo aligned_storage;
  ASSERT_NO_FATAL_FAILURE(
      CollectCalc(graph, "CalcTensorSizeFromStorage", {1U, 3U}, 5U, true, ge::DT_STRING, aligned_storage));
  AppendKernel(program.main, std::move(aligned_storage));
  KernelProgramInfo unaligned_storage;
  ASSERT_NO_FATAL_FAILURE(
      CollectCalc(graph, "CalcUnalignedTensorSizeFromStorage", {1U, 3U}, 6U, false, ge::DT_FLOAT, unaligned_storage));
  AppendKernel(program.main, std::move(unaligned_storage));
  KernelProgramInfo overflow_probe;
  overflow_probe.execution_node_name = "verify_overflow";
  overflow_probe.kernel_type = "Om2CalcSizeOverflowProbe";
  overflow_probe.impl_type = KernelImplType::kCodegenImpl;
  overflow_probe.code_builder = std::make_shared<CalcSizeOverflowProbe>();
  AppendKernel(program.main, std::move(overflow_probe));
  AppendCalcIoProbe(program.main, false);
}

void CompileCalcProgram(ProgramInfo &program, GertModelDataFile &so) {
  ProgramBodyCodegenOption option;
  option.model_name = "lightweight_calc";
  option.interface_file_name = "lightweight_calc.h";
  option.source_file_name = "lightweight_calc.cpp";
  option.makefile_file_name = "Makefile";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
}

void CheckCalibratedPadding(const GertModelDataFile &so, const GertModelLoadConfig &load, const GertModelRunConfig &run,
                            std::array<void *, 4U> &io, Shape &shape, const std::array<uint64_t, 3U> &result) {
  const auto *registered = KernelRegistry::GetInstance().FindKernelInfo(kPaddingProbeKernel);
  ASSERT_NE(registered, nullptr);
  ScopedCalcPaddingProbe probe(*registered);
  ge::om2_test::GeneratedModelRunner calibrated;
  ASSERT_TRUE(calibrated.Open(so)) << calibrated.Error();
  ASSERT_EQ(calibrated.Load(load), ACL_SUCCESS);
  io[1U] = &shape;
  shape = Shape{17};
  ASSERT_EQ(calibrated.Run(run), ACL_SUCCESS);
  // The probe result 128 encodes 96 bytes of padding. Padded float[17] rounds to 96 first.
  EXPECT_EQ(result[0U], 192U);
  EXPECT_EQ(result[2U], 6U);
  EXPECT_EQ(calibrated.Unload(), ACL_SUCCESS);
}

TEST_F(LightweightCalcUT, GeneratedSoMatchesRt2ShapeStoragePaddingAndPackedSizes) {
  // slow_test_limit = 5000
  // Compiles generated model SOs as part of this test.
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig",
        "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0' "
        "LDLIBS='-lgert -lregister -lopp_registry -lmetadef -lacl_rt -lc_sec'"}});
  auto program = program_body_fixture::LifecycleProgram();
  ASSERT_NO_FATAL_FAILURE(PrepareCalcProgram(program));

  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(CompileCalcProgram(program, so));

  ge::DataType dtype = ge::DT_INT4;
  Shape shape{17};
  StorageShape storage{{37}, {3}};
  std::array<uint64_t, 3U> result{};
  std::array<void *, 4U> io{&dtype, &shape, &storage, result.data()};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = io.data();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  GertModelRunConfig run;

  uint64_t aligned_shape = 0U;
  uint64_t aligned_storage_size = 0U;
  ASSERT_EQ(CalcAlignedSizeByShape(shape, ge::DT_FLOAT, aligned_shape), ge::GRAPH_SUCCESS);
  ASSERT_EQ(CalcAlignedSizeByShape(storage.GetStorageShape(), ge::DT_STRING, aligned_storage_size), ge::GRAPH_SUCCESS);
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  EXPECT_EQ(result, (std::array<uint64_t, 3U>{aligned_shape, aligned_storage_size, 2U}));

  dtype = ge::DT_UINT16;
  shape = Shape{std::numeric_limits<int64_t>::max()};
  EXPECT_NE(runner.Run(run), ACL_SUCCESS);
  shape = Shape{0, -1};
  ASSERT_EQ(CalcAlignedSizeByShape(shape, ge::DT_FLOAT, aligned_shape), ge::GRAPH_SUCCESS);
  ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
  EXPECT_EQ(result, (std::array<uint64_t, 3U>{aligned_shape, aligned_storage_size, 6U}));

  io[1U] = nullptr;
  EXPECT_NE(runner.Run(run), ACL_SUCCESS);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);

  ASSERT_NO_FATAL_FAILURE(CheckCalibratedPadding(so, load, run, io, shape, result));
}
}  // namespace
}  // namespace om2
}  // namespace gert
