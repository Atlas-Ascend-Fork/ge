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
#define OM2_UNLIKELY(cond) (!!(cond))
#include "common/om2/dynamic_runtime/kernel/om2_dyn_calc_tensor_size.h"
#undef OM2_UNLIKELY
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
  const KernelCollectContext context{*node, inputs, outputs, input_values, restored};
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
    CodegenKernelDesc spec;
    ASSERT_EQ(kernel.code_builder->DescribeKernel(spec), ge::GRAPH_SUCCESS);
    const bool by_shift = item.shift != generic;
    EXPECT_EQ(spec.helper, by_shift ? "CalcOm2TensorSizeByShift" : "CalcOm2TensorSizeGeneric");
    ASSERT_EQ(spec.const_args.size(), item.constant ? 3U : 2U);
    EXPECT_EQ(std::get<bool>(spec.const_args.back()), true);
    EXPECT_EQ(std::get<bool>(spec.const_args[spec.const_args.size() - 2U]), false);
    if (by_shift) {
      EXPECT_EQ(std::get<uint32_t>(spec.const_args[0U]), item.shift);
    } else if (item.constant) {
      EXPECT_EQ(std::get<int32_t>(spec.const_args[0U]), static_cast<int32_t>(item.dtype));
    }
    EXPECT_TRUE(spec.needs_padding);
    EXPECT_EQ(spec.chains, item.constant ? (std::vector<uint32_t>{2U, 3U}) : (std::vector<uint32_t>{2U, 3U, 1U}));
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
    CodegenKernelDesc spec;
    ASSERT_NE(calc_info.code_builder, nullptr);
    ASSERT_EQ(calc_info.code_builder->DescribeKernel(spec), ge::GRAPH_SUCCESS);
    ASSERT_EQ(spec.const_args.size(), fold_dtype ? 3U : 2U);
    EXPECT_EQ(spec.helper, fold_dtype ? "CalcOm2TensorSizeByShift" : "CalcOm2TensorSizeGeneric");
    EXPECT_EQ(spec.chains.size(), fold_dtype ? 2U : 3U);
    if (!fold_dtype) {
      EXPECT_EQ(spec.chains.back(), dtype_chain);
    }
  }
}

ge::graphStatus SeedCalcInputs(KernelContext *context) {
  const auto *io = context->GetInputValue<void **>(0U);
  *context->GetOutputPointer<ge::DataType>(0U) = *static_cast<const ge::DataType *>(io[0U]);
  context->GetOutput(1U)->Set(io[1U], nullptr);
  context->GetOutput(2U)->Set(io[2U], nullptr);
  return ge::GRAPH_SUCCESS;
}
ge::graphStatus ObserveCalcOutputs(KernelContext *context) {
  const auto *io = context->GetInputValue<void **>(0U);
  auto *result = static_cast<uint64_t *>(io[3U]);
  for (size_t i = 0U; i < 3U; ++i) {
    result[i] = context->GetInputValue<uint64_t>(i + 1U);
  }
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2SeedCalcProbe).RunFunc(SeedCalcInputs);
REGISTER_KERNEL(Om2ObserveCalcProbe).RunFunc(ObserveCalcOutputs);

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
  kernel.kernel_type = bind_inputs ? "Om2SeedCalcProbe" : "Om2ObserveCalcProbe";
  kernel.impl_type = KernelImplType::kRunFuncImpl;
  kernel.inputs = {{0U, Om2ValueType::kVoidPtr}};
  if (bind_inputs) {
    kernel.outputs = {
        {1U, Om2ValueType::kGeDataType}, {2U, Om2ValueType::kGertShapePtr}, {3U, Om2ValueType::kGertStorageShapePtr}};
  } else {
    for (uint32_t id = 4U; id < 7U; ++id) {
      kernel.inputs.push_back({id, Om2ValueType::kUInt64T});
    }
  }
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
  AppendCalcIoProbe(program.main, false);
}

void CompileCalcProgram(ProgramInfo &program, GertModelDataFile &so) {
  ProgramBodyCodegenOption option;
  option.model_name = "lightweight_calc";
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
  // slow_test_limit = 10000
  // Compiles two model SOs to check original and alias-named Calc operations.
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
  for (auto &kernel : program.main.kernels) {
    if (kernel.impl_type == KernelImplType::kCodegenImpl) {
      kernel.kernel_type = "CalcAlias_" + kernel.kernel_type;
    }
  }
  GertModelDataFile renamed_so;
  ASSERT_NO_FATAL_FAILURE(CompileCalcProgram(program, renamed_so));
  result.fill(0U);
  ASSERT_NO_FATAL_FAILURE(CheckCalibratedPadding(renamed_so, load, run, io, shape, result));
}
TEST_F(LightweightCalcUT, ShiftRejectsInvalidWidthAndOverflowWithoutWritingOutput) {
  Shape shape{std::numeric_limits<int64_t>::max()};
  Chain input{};
  input.Set(&shape, nullptr);
  Chain output{};
  output.GetValue<uint64_t>() = 19U;
  for (const uint32_t shift : {64U, 1U}) {
    EXPECT_EQ(::om2::CalcOm2TensorSizeByShift(input, output, 0U, shift, false, false), ACL_ERROR_FAILURE);
    EXPECT_EQ(output.GetValue<uint64_t>(), 19U);
  }
  shape = Shape{-1};
  EXPECT_EQ(::om2::CalcOm2TensorSizeByShift(input, output, 0U, 0U, false, false), ACL_ERROR_FAILURE);
  EXPECT_EQ(output.GetValue<uint64_t>(), 19U);
  shape = Shape{std::numeric_limits<int64_t>::max()};
  EXPECT_EQ(::om2::CalcOm2TensorSizeByShift(input, output, 0U, 0U, false, false), ACL_SUCCESS);
  EXPECT_EQ(output.GetValue<uint64_t>(), static_cast<uint64_t>(std::numeric_limits<int64_t>::max()));
}

TEST_F(LightweightCalcUT, AlignmentRejectsBothOverflowsAndPreservesZeroMinimum) {
  const auto maximum = std::numeric_limits<uint64_t>::max();
  uint64_t output = 19U;
  EXPECT_EQ(::om2::PublishOm2TensorSize(maximum, 0U, true, output), ACL_ERROR_FAILURE);
  EXPECT_EQ(output, 19U);
  EXPECT_EQ(::om2::PublishOm2TensorSize(maximum - 31U, 32U, true, output), ACL_ERROR_FAILURE);
  EXPECT_EQ(output, 19U);
  EXPECT_EQ(::om2::PublishOm2TensorSize(0U, 0U, true, output), ACL_SUCCESS);
  EXPECT_EQ(output, 32U);
  EXPECT_EQ(::om2::PublishOm2TensorSize(0U, 0U, false, output), ACL_SUCCESS);
  EXPECT_EQ(output, 0U);
}

TEST_F(LightweightCalcUT, GenericChainOverloadsMatchStringAndPackedSizes) {
  uint64_t aligned_byte = 0U;
  ASSERT_EQ(CalcAlignedSizeByShape(Shape{1}, ge::DT_UINT8, aligned_byte), ge::GRAPH_SUCCESS);
  ASSERT_GE(aligned_byte, 32U);
  const auto padding = aligned_byte - 32U;
  Shape shape{17};
  Chain input{};
  input.Set(&shape, nullptr);
  Chain output{};
  Chain dtype_chain{};
  for (const auto dtype : {ge::DT_STRING, ge::DT_STRING_REF, ge::DT_INT4}) {
    dtype_chain.GetValue<ge::DataType>() = dtype;
    for (const bool aligned : {false, true}) {
      uint64_t expected = 19U;
      const auto size = ge::GetSizeInBytes(shape.GetShapeSize(), dtype);
      const auto expected_ret =
          aligned ? CalcAlignedSizeByShape(shape, dtype, expected) : (size < 0 ? ge::GRAPH_FAILED : ge::GRAPH_SUCCESS);
      if (!aligned && size >= 0) {
        expected = static_cast<uint64_t>(size);
      }
      if (expected_ret != ge::GRAPH_SUCCESS) {
        expected = 19U;
      }
      for (const bool dynamic : {false, true}) {
        output.GetValue<uint64_t>() = 19U;
        const auto ret = dynamic ? ::om2::CalcOm2TensorSizeGeneric(input, output, dtype_chain, aligned ? padding : 0U,
                                                                   false, aligned)
                                 : ::om2::CalcOm2TensorSizeGeneric(input, output, aligned ? padding : 0U,
                                                                   static_cast<int32_t>(dtype), false, aligned);
        EXPECT_EQ(ret, expected_ret == ge::GRAPH_SUCCESS ? ACL_SUCCESS : ACL_ERROR_FAILURE);
        EXPECT_EQ(output.GetValue<uint64_t>(), expected);
      }
    }
  }
}

}  // namespace
}  // namespace om2
}  // namespace gert
