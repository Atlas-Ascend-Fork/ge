/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include "common/om2/dynamic_codegen/makefile_emitter.h"
#include "common/om2/dynamic_codegen/plan_emitter.h"
#include "common/om2/dynamic_runtime/om2_dyn_runtime_api.h"
#include "common/om2/dynamic_codegen/prepare/gert_source_op_json.h"
#include "exe_graph/runtime/compute_node_info.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "framework/common/gert_model_data_utils.h"
#include "program_body_codegen_fixture.h"
#include "exe_graph/runtime/continuous_buffer.h"
#include "exe_graph/runtime/context_extend.h"
#include "common/om2/dynamic_codegen/info_collect/exec_const_packer.h"
#include "common/om2/dynamic_codegen/exec_emitter.h"
#include "common/om2/dynamic_codegen/info_collect/kernel/engine/aicore/resolve_func_handle_kernel_code_builder.h"
#include <array>
#include <cstring>
#include <filesystem>
#include <limits>
#include <utility>
#include "stub/gert_runtime_stub.h"
#include "faker/kernel_run_context_facker.h"
#include "common/om2/dynamic_codegen/pass/program_optimizer.h"

namespace gert {
namespace om2 {
namespace {
ProgramBodyCodegenOption CoverageOptions() {
  ProgramBodyCodegenOption option;
  option.model_name = "constant_coverage";
  option.source_file_name = "constant_coverage.cpp";
  option.makefile_file_name = "Makefile";
  return option;
}

std::string GeneratedText(const ProgramBodyCodegenResult &result) {
  std::string text;
  for (const auto &artifact : result.artifacts) {
    text.append(reinterpret_cast<const char *>(artifact.data.get()), artifact.data_size);
  }
  return text;
}

void GeneratedArtifactText(const ProgramBodyCodegenResult &result, std::string_view name, std::string &text) {
  const auto file = std::find_if(result.artifacts.begin(), result.artifacts.end(), [name](const auto &artifact) {
    return std::string_view(GertGetStr(artifact.file_name)) == name;
  });
  ASSERT_NE(file, result.artifacts.end()) << name;
  ASSERT_NE(file->data, nullptr);
  ASSERT_GT(file->data_size, 0U);
  text.assign(reinterpret_cast<const char *>(file->data.get()), file->data_size);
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

void CheckCustomConstRequirementMacros() {
  for (const auto *initializer :
       {"process_local_pointer", "null_pointer", "tensor_data_offset", "gert_tensor_data_object", "gert_tensor"}) {
    SCOPED_TRACE(initializer);
    RuntimeSourceRequirements requirements;
    GeneratedProgramSources sources;
    requirements.AddConstant(initializer);
    ASSERT_TRUE(requirements.Finalize(sources, "model.cpp"));
    EXPECT_TRUE(requirements.RuntimeDefines().empty());
  }
  const std::array<std::pair<const char *, const char *>, 3U> retained{{
      {"aicpu_host_proc_func", "OM2_RUNTIME_AICPU_HOST"},
      {"model_buffer_data", "OM2_RUNTIME_MODEL_BUFFER"},
      {"gert_tensor_data", "OM2_RUNTIME_GERT_TENSOR_DATA"},
  }};
  for (const auto &item : retained) {
    SCOPED_TRACE(item.first);
    RuntimeSourceRequirements requirements;
    GeneratedProgramSources sources;
    requirements.AddConstant(item.first);
    ASSERT_TRUE(requirements.Finalize(sources, "model.cpp"));
    EXPECT_EQ(requirements.RuntimeDefines(), "#define " + std::string(item.second) + " 1\n");
  }
}

TEST(ProgramCodegenCoverage, EmitsCustomRestoreFunctionAndParsedTensorData) {
  ASSERT_NO_FATAL_FAILURE(CheckCustomConstRequirementMacros());
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"aicpu_host_proc_func", "&InitAicpuHostProcFuncConst,"},
      {"tensor_data_offset", "&InitTensorDataOffsetConst,"},
      {"process_local_pointer", "&InitProcessLocalPointerConst,"},
      {"null_pointer", "&InitNullPointerConst,"},
      {"CustomRestore", "&CustomRestore,"},
      {"gert_tensor_data", "TensorDataObjectConstDef kSharedArray0[] = {{0ULL, 0ULL, 0}};"},
      {"gert_tensor_data_object", "TensorDataObjectConstDef kSharedArray0[] = {{0ULL, 0ULL, 0}};"}};
  for (const auto &item : cases) {
    auto program = ConstantProgram();
    const auto payload = item.first == "gert_tensor_data_object" ? "0,0,0" : "0,0,0,-1";
    program.custom_const_chains.push_back(StringRestore(item.first, payload));
    ProgramBodyCodegenResult result;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_NE(GeneratedText(result).find(item.second), std::string::npos) << item.first;
    if (item.first == "gert_tensor_data" || item.first == "gert_tensor_data_object") {
      const auto constructor =
          item.first == "gert_tensor_data" ? "InitGertTensorDataConst" : "InitTensorDataObjectConst";
      EXPECT_NE(GeneratedText(result).find("&" + std::string(constructor) + ", ::om2::shared_data::kSharedArray0"),
                std::string::npos);
    }
  }
}

TEST(ProgramCodegenCoverage, DeduplicatesOnlyExplicitReadonlyLeavesByCompleteKey) {
  codegen_detail::PlanArrays arrays;
  struct Leaf {
    const char *first;
    const char *second;
    const char *changed;
  };
  const std::array<Leaf, 4U> leaves{
      {{"uint8_t", "1U, 2U", "1U, 3U"},
       {"GeneratedTensorDescDef", "{1, 2, 3, 4U, 5ULL, true}", "{1, 2, 3, 4U, 5ULL, false}"},
       {"GeneratedAnchorDef", "{1U, 2U}", "{1U, 3U}"},
       {"int64_t", "-1LL, 3LL", "-2LL, 3LL"}}};
  for (const auto &leaf : leaves) {
    const auto first = arrays.DeclareLeaf(leaf.first, leaf.second, 1U);
    EXPECT_EQ(arrays.DeclareLeaf(leaf.first, leaf.second, 1U), first);
    EXPECT_NE(arrays.DeclareLeaf(leaf.first, leaf.second, 2U), first);
    EXPECT_NE(arrays.DeclareLeaf(leaf.first, leaf.changed, 1U), first);
    EXPECT_NE(arrays.DeclareLeaf("DifferentType", leaf.second, 1U), first);
    EXPECT_EQ(arrays.DeclareLeaf(leaf.first, "", 0U), "nullptr");
    EXPECT_EQ(arrays.LeafRef(leaf.first, "", 0U), "{nullptr, 0U}");
  }
  EXPECT_EQ(arrays.Declare("MutableRecord", "{1U}", 1U), arrays.Declare("MutableRecord", "{1U}", 1U));
  EXPECT_EQ(arrays.Ref("Wrapper", "{1U}", 1U), arrays.Ref("Wrapper", "{1U}", 1U));
  EXPECT_EQ((arrays.MovedSource() + arrays.LocalSource()).find("[] = {};"), std::string::npos);
}

std::pair<std::string, std::string> EmitSevenShapeLeaves(const codegen_detail::ModelIoCodegenInfo &io) {
  codegen_detail::DynamicProgramModel model{};
  model.structured_resources.model_desc.inputs = {io};
  codegen_detail::PlanArrays arrays;
  std::string metadata;
  codegen_detail::EmitStructuredResources(model, {0U}, {}, metadata, arrays);
  return {metadata, (arrays.MovedSource() + arrays.LocalSource())};
}

TEST(ProgramCodegenCoverage, PoolsSevenShapeDimensionsWithoutMergingIndependentRanks) {
  const codegen_detail::ModelDescCodegenInfo empty;
  EXPECT_EQ(empty.reusable_stream_num, 0U);
  EXPECT_EQ(empty.reusable_event_num, 0U);
  EXPECT_EQ(empty.reusable_notify_num, 0U);
  EXPECT_EQ(empty.attached_stream_num, 0U);
  codegen_detail::ModelIoCodegenInfo io{};
  io.name = "seven_shapes";
  io.storage_shape = {2U, {1, 2}};
  io.origin_shape = {2U, {1, 2}};
  io.storage_shape_range = {{2U, {-1, 3}}, {0U, {}}};
  io.origin_shape_range = {{std::numeric_limits<size_t>::max(), {}}, {3U, {1, 2, 4}}};
  io.aipp_shape = {1U, {-1, 3}};
  const auto first = EmitSevenShapeLeaves(io);
  EXPECT_EQ(first, EmitSevenShapeLeaves(io));
  const auto &source = first.second;
  EXPECT_NE(source.find("int64_t kSharedArray0[] = {1LL, 2LL, };"), std::string::npos);
  EXPECT_NE(source.find("int64_t kSharedArray1[] = {-1LL, 3LL, };"), std::string::npos);
  EXPECT_NE(source.find("int64_t kSharedArray2[] = {1LL, 2LL, 4LL, };"), std::string::npos);
  EXPECT_EQ(source.find("const int64_t kSharedArray3"), std::string::npos);
  EXPECT_NE(source.find("{::om2::shared_data::kSharedArray1, 2U, 2U}"), std::string::npos);
  EXPECT_NE(source.find("{::om2::shared_data::kSharedArray1, 2U, 1U}"), std::string::npos);
  EXPECT_NE(source.find("{nullptr, 0U, 0U}"), std::string::npos);
  EXPECT_NE(source.find("{nullptr, 0U, static_cast<size_t>(-1)}"), std::string::npos);
}

bool HasExpectedLeafMetadata(const ComputeNodeInfo *info) {
  return info != nullptr && info->GetInputsNum() == 1U && info->GetOutputsNum() == 1U && info->GetIrInputsNum() == 1U &&
         info->GetIrOutputsNum() == 1U && info->GetAttrs() != nullptr && info->GetAttrs()->GetInt(0U) != nullptr;
}

ge::graphStatus CheckMetadataLeafCopies(const KernelContext *context, uint64_t *events) {
  const auto *info = static_cast<const ComputeNodeInfo *>(context->GetComputeNodeExtend());
  if (!HasExpectedLeafMetadata(info)) {
    return ge::GRAPH_FAILED;
  }
  const bool first = events[0U] % 2U == 0U;
  const bool changed = first && events[0U] != 0U;
  if (*info->GetAttrs()->GetInt(0U) != (changed ? -8 : -7) ||
      info->GetInputTdInfo(0U)->GetDataType() != (changed ? ge::DT_UINT8 : ge::DT_INT64) ||
      info->GetInputInstanceInfo(0U)->GetInstanceStart() != (changed ? 9U : 0U) ||
      info->GetOutputTdInfo(0U)->GetDataType() != ge::DT_INT64 ||
      info->GetOutputInstanceInfo(0U)->GetInstanceStart() != 0U) {
    return ge::GRAPH_FAILED;
  }
  if (first) {
    events[1U] = reinterpret_cast<uintptr_t>(info);
    *const_cast<int64_t *>(info->MutableAttrs()->GetInt(0U)) = -8;
    info->MutableInputTdInfo(0U)->SetDataType(ge::DT_UINT8);
    info->MutableInputInstanceInfo(0U)->SetInstanceStart(9U);
  } else {
    const auto *previous = reinterpret_cast<const ComputeNodeInfo *>(events[1U]);
    if (previous->GetAttrs() == info->GetAttrs() || previous->GetInputTdInfo(0U) == info->GetInputTdInfo(0U) ||
        previous->GetInputInstanceInfo(0U) == info->GetInputInstanceInfo(0U)) {
      return ge::GRAPH_FAILED;
    }
  }
  return ge::GRAPH_SUCCESS;
}

void AttachComputeMetadata(ProgramInfo &program, const std::vector<std::string> &jsons) {
  ge::ExecuteGraph graph("leaf_metadata");
  bg::BufferPool strings;
  bg::BufferPool records;
  for (size_t index = 0U; index < jsons.size(); ++index) {
    const auto name = "leaf_" + std::to_string(index);
    auto *node = graph.AddNode(std::make_shared<ge::OpDesc>(name, "NoOp"));
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDescBarePtr(), attr::kSourceOp, jsons[index]));
    std::unique_ptr<uint8_t[]> record;
    size_t size = 0U;
    ASSERT_EQ(BuildComputeNodeInfoFromSourceOp(*node, strings, record, size), ge::GRAPH_SUCCESS);
    ASSERT_EQ(records.AddBuf(record.get(), size), index);
    auto kernel = program.main.kernels.front();
    kernel.compute_node_index = static_cast<uint32_t>(index);
    if (index == 0U) {
      program.main.kernels[0U] = std::move(kernel);
    } else {
      program.main.kernels.push_back(std::move(kernel));
      auto step = program.main.regions[0U].steps.front();
      step.kernel_index = static_cast<uint32_t>(index);
      program.main.regions[0U].steps.push_back(step);
    }
  }
  program.resources.buffer = program_body_fixture::SerializePool(strings);
  program.resources.compute_node_infos = program_body_fixture::SerializePool(records);
}

void AttachLeafComputeMetadata(ProgramInfo &program) {
  std::vector<std::string> jsons;
  for (size_t index = 0U; index < 2U; ++index) {
    const auto name = "leaf_" + std::to_string(index);
    std::string json = R"({
      "version":1,"name":"leaf","type":"LeafProbe",
      "inputs":[{"dtype":"DT_INT64","origin_format":2,"storage_format":2}],
      "outputs":[{"dtype":"DT_INT64","origin_format":2,"storage_format":2}],
      "ir_inputs":[{"start":0,"count":1}],"ir_outputs":[{"start":0,"count":1}],
      "attrs":[{"name":"axis","type":"int64","value":-7}]
    })";
    json.replace(json.find("\"leaf\""), 6U, "\"" + name + "\"");
    jsons.push_back(std::move(json));
  }
  ASSERT_NO_FATAL_FAILURE(AttachComputeMetadata(program, jsons));
}

ge::graphStatus CheckRestoredLeafCopies(KernelContext *context) {
  auto *events = context->GetInputValue<uint64_t *>(0U);
  auto *model = context->GetInputValue<ModelDesc *>(1U);
  if (events == nullptr || model == nullptr || model->GetInputDesc(0U) == nullptr) {
    return ge::GRAPH_FAILED;
  }
  const auto *io = model->GetInputDesc(0U);
  auto &storage = model->MutableInputDesc(0U)->MutableStorageShape();
  const auto &origin = io->GetOriginShape();
  if (&storage == &origin || storage.GetDim(0U) != (events[0U] == 0U ? 2 : 99) || origin.GetDim(0U) != 2 ||
      io->GetStorageShapeRange().GetMin() != Shape({2, 3}) || io->GetStorageShapeRange().GetMax() != Shape({2, 3}) ||
      io->GetOriginShapeRange().GetMin() != Shape({2, 3}) || io->GetOriginShapeRange().GetMax() != Shape({2, 3}) ||
      io->GetAippShape() != Shape({2, 3})) {
    return ge::GRAPH_FAILED;
  }
  if (CheckMetadataLeafCopies(context, events) != ge::GRAPH_SUCCESS) {
    return ge::GRAPH_FAILED;
  }
  storage.SetDim(0U, 99);
  ++events[0U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2RestoredLeafCopiesProbe).RunFunc(CheckRestoredLeafCopies);

void PrepareLeafCopyProgram(ProgramInfo &program) {
  program = program_body_fixture::RegistryBindingProgram(false);
  ModelIoEntry entry;
  entry.name = "pooled_input";
  entry.desc = ge::GeTensorDesc(ge::GeShape({2, 3}), ge::FORMAT_ND, ge::DT_FLOAT);
  entry.desc.SetOriginShape(ge::GeShape({2, 3}));
  ASSERT_EQ(entry.desc.SetShapeRange({{2, 2}, {3, 3}}), ge::GRAPH_SUCCESS);
  ASSERT_EQ(entry.desc.SetOriginShapeRange({{2, 2}, {3, 3}}), ge::GRAPH_SUCCESS);
  entry.has_aipp_dims = true;
  entry.aipp_dims = {2, 3};
  bg::BufferPool model;
  bg::BufferPool::BufId id = 0U;
  ASSERT_EQ(BuildModelDescBuffer({entry}, {}, {}, model, id), ge::GRAPH_SUCCESS);
  program.resources.model_desc = program_body_fixture::SerializePool(model);
  program.chains.push_back({2U, ChainSourceKind::kModelInput, ChainBindingPhase::kNone, ChainBindingKind::kNone, 0});
  auto &kernel = program.main.kernels[0U];
  program_body_fixture::UseRegisteredKernel(kernel, "Om2RestoredLeafCopiesProbe", {{0U}, {1U}});
}

void CheckRestoredLeafSharing(const ProgramBodyCodegenResult &generated, const std::string &name) {
  std::string source;
  ASSERT_NO_FATAL_FAILURE(GeneratedArtifactText(generated, name, source));
  for (const auto *type : {"uint8_t", "GeneratedTensorDescDef", "GeneratedAnchorDef", "int64_t"}) {
    const auto declaration = "const " + std::string(type) + " kSharedArray";
    const auto first = source.find(declaration);
    ASSERT_NE(first, std::string::npos) << type;
    EXPECT_EQ(source.find(declaration, first + declaration.size()), std::string::npos) << type;
  }
}

class LeafRestoreSoUT : public ge::om2_test::DynamicPackageTest {};
ge::graphStatus CheckVariableIrCounts(KernelContext *context) {
  auto *events = context->GetInputValue<uint64_t *>(0U);
  const auto *info = static_cast<const ComputeNodeInfo *>(context->GetComputeNodeExtend());
  if (events == nullptr || info == nullptr) {
    return ge::GRAPH_FAILED;
  }
  const bool full = events[0U] % 2U == 0U;
  if (info->GetIrInputsNum() != (full ? 1U : 0U) || info->GetIrOutputsNum() != (full ? 2U : 0U) ||
      info->GetInputsNum() != (full ? 3U : 0U) || info->GetOutputsNum() != (full ? 2U : 0U)) {
    return ge::GRAPH_FAILED;
  }
  if (full && (info->GetInputInstanceInfo(0U)->GetInstanceNum() != 3U ||
               info->GetOutputInstanceInfo(1U)->GetInstanceStart() != 1U)) {
    return ge::GRAPH_FAILED;
  }
  ++events[0U];
  return ge::GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2VariableIrCountsProbe).RunFunc(CheckVariableIrCounts);

TEST_F(LeafRestoreSoUT, RestoresVariadicIrAnchorCountsAndEmptyIrMetadata) {
  // slow_test_limit = 5000
  // Compiles one SO with variadic and empty IR metadata, then checks both restored records.
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  GertRuntimeStub runtime;
  auto program = program_body_fixture::RegistryBindingProgram(false);
  program_body_fixture::UseRegisteredKernel(program.main.kernels[0U], "Om2VariableIrCountsProbe", {{0U}});
  const std::vector<std::string> jsons{
      R"({"version":1,"name":"variadic","type":"Probe",
        "inputs":[{"dtype":"DT_INT64","origin_format":2,"storage_format":2},{"dtype":"DT_INT64","origin_format":2,"storage_format":2},{"dtype":"DT_INT64","origin_format":2,"storage_format":2}],
        "outputs":[{"dtype":"DT_INT64","origin_format":2,"storage_format":2},{"dtype":"DT_INT64","origin_format":2,"storage_format":2}],
        "ir_inputs":[{"start":0,"count":3}],
        "ir_outputs":[{"start":0,"count":1},{"start":1,"count":1}],"attrs":[]})",
      R"({"version":1,"name":"empty","type":"Probe","inputs":[],"outputs":[],"ir_inputs":[],"ir_outputs":[],"attrs":[]})"};
  ASSERT_NO_FATAL_FAILURE(AttachComputeMetadata(program, jsons));
  auto option = CoverageOptions();
  option.model_name = "ir_count_probe";
  option.source_file_name = "ir_count_probe.cpp";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  uint64_t events[1U]{};
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  for (size_t i = 0U; i < 2U; ++i) {
    ASSERT_EQ(runner.Run({}), ACL_SUCCESS);
  }
  EXPECT_EQ(events[0U], 4U);
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(LeafRestoreSoUT, RestoresSharedReadonlyDimensionsIntoIndependentWritableCopies) {
  // slow_test_limit = 10000
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  GertRuntimeStub runtime;
  ProgramInfo program;
  ASSERT_NO_FATAL_FAILURE(PrepareLeafCopyProgram(program));
  ASSERT_NO_FATAL_FAILURE(AttachLeafComputeMetadata(program));
  auto option = CoverageOptions();
  option.model_name = "leaf_copy_probe";
  option.source_file_name = "leaf_copy_probe.cpp";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, generated), ge::SUCCESS);
  ASSERT_NO_FATAL_FAILURE(CheckRestoredLeafSharing(generated, option.source_file_name));
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  uint64_t events[2U]{};
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = events;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  Tensor input;
  Tensor *inputs[] = {&input};
  GertModelRunConfig run;
  run.input_count = 1U;
  run.input_data = inputs;
  for (size_t cycle = 0U; cycle < 2U; ++cycle) {
    events[0U] = 0U;
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_EQ(events[0U], 4U);
    ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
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
  EXPECT_NE(GeneratedText(result).find("&CustomBytes, ::om2::shared_data::kSharedArray0"), std::string::npos);
  EXPECT_NE(GeneratedText(result).find("uint8_t kSharedArray0[] = {2U, 4U, 255U, };"), std::string::npos);
  program.custom_const_chains = {StringRestore("CustomRestore", "quote\" slash\\ line\n")};
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_NE(GeneratedText(result).find("quote\\\" slash\\\\ line\\n"), std::string::npos);
}

TEST(ProgramCodegenCoverage, EmitsExecConstTableAlongsideCustomRestore) {
  auto program = ConstantProgram();
  program.chains.push_back({1U, ChainSourceKind::kConstant});
  program.custom_const_chains = {StringRestore("null_pointer", "0")};
  ExecConstPacker packer;
  const uint32_t scalar = 123456789U;
  ASSERT_EQ(packer.Add(1U, &scalar, sizeof(scalar), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("&InitNullPointerConst, "), std::string::npos);
  EXPECT_NE(text.find("{1U, 0ULL, 0ULL, 4ULL, false, true}"), std::string::npos);
  EXPECT_NE(text.find("kExecConstTotalSize = " + std::to_string(program.exec_const_blob.size()) + "ULL"),
            std::string::npos);
  EXPECT_NE(text.find("kExecConstHash = " + std::to_string(program.exec_const_hash) + "ULL"), std::string::npos);
  std::string model_source;
  ASSERT_NO_FATAL_FAILURE(GeneratedArtifactText(result, CoverageOptions().source_file_name, model_source));
  EXPECT_EQ(model_source.find("123456789"), std::string::npos);
}

KernelProgramInfo ShapeIdentityProducer() {
  ge::ExecuteGraph graph("shape_identity");
  const auto *node = graph.AddNode(std::make_shared<ge::OpDesc>("producer", "IdentityShape"));
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("IdentityShape");
  KernelProgramInfo kernel;
  const std::vector<uint32_t> inputs{1U}, outputs{0U};
  EXPECT_EQ(builder->Collect(KernelCollectContext(*node, inputs, outputs, {}, {}), kernel), ge::GRAPH_SUCCESS);
  kernel.execution_node_name = "producer";
  kernel.impl_type = builder->GetImplType();
  kernel.code_builder = std::move(builder);
  return kernel;
}

ProgramInfo FusionProgram() {
  auto program = ConstantProgram();
  program.chains[0].source_kind = ChainSourceKind::kKernelOutput;
  program.chains.push_back({1U, ChainSourceKind::kConstant});
  program.chains.push_back({2U, ChainSourceKind::kKernelOutput});
  auto producer = program_body_fixture::PointKernel({1U}, {0U});
  producer.execution_node_name = "producer";
  auto consumer = program_body_fixture::PointKernel({0U}, {2U});
  consumer.execution_node_name = "consumer";
  program.main.kernels = {producer, consumer};
  ProgramStep first;
  first.kernel_index = 0U;
  ProgramStep second;
  second.kernel_index = 1U;
  program.main.regions = {{{first, second}}};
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
  EXPECT_NE(text.find("gert::Chain local_chain_1{};"), std::string::npos);
  EXPECT_NE(text.find("PointLightweightFromInputs({{&(*binding[2U].chain), &local_chain_1}})"), std::string::npos);
  EXPECT_NE(text.find("PointLightweightFromInputs({{&local_chain_1, &(*binding[4U].chain)}})"), std::string::npos);
  EXPECT_NE(text.find("static ge::graphStatus Exec_Fused2_PointFromInputs("), std::string::npos);
  EXPECT_NE(text.find("1073741824U, 0U, &Exec_Fused2_PointFromInputs"), std::string::npos);
}

TEST(ProgramCodegenCoverage, FusesUnconnectedGeneratedWorkInGroupsOfAtMostSixteen) {
  auto program = FusionProgram();
  auto kernel = program_body_fixture::PointKernel();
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
    EXPECT_NE(text.find(name), std::string::npos);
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
    const bool fused = GeneratedText(result).find("main_fused_") != std::string::npos;
    EXPECT_EQ(fused, kind == KernelImplType::kEmptyImpl);
  }
}

TEST(ProgramCodegenCoverage, KeepsIndependentOccurrenceOfFusedKernel) {
  auto program = FusionProgram();
  auto registered = program.main.kernels.front();
  registered.kernel_type = "NoOp";
  registered.impl_type = KernelImplType::kRunFuncImpl;
  registered.code_builder.reset();
  registered.inputs.clear();
  registered.outputs.clear();
  program.main.kernels.push_back(registered);
  ProgramStep separator;
  separator.kernel_index = 2U;
  ProgramStep repeated;
  repeated.kernel_index = 0U;
  program.main.regions[0].steps.push_back(separator);
  program.main.regions[0].steps.push_back(repeated);
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("static ge::graphStatus Exec_PointFromInputs("), std::string::npos);
  EXPECT_NE(text.find("static ge::graphStatus Exec_Fused2_PointFromInputs("), std::string::npos);
  EXPECT_NE(text.find("{0U, 0U, &Exec_PointFromInputs<false>}"), std::string::npos);
  EXPECT_NE(text.find("{1073741824U, 1U, &Exec_Fused2_PointFromInputs<false>}"), std::string::npos);
  EXPECT_NE(text.find("kMainSequenceOps[] = {1U,0U,1U,};"), std::string::npos);
  EXPECT_NE(text.find("std::array<DirectImplDef, 2U>"), std::string::npos);
}

TEST(ProgramCodegenCoverage, LocalizesNonadjacentMembersButPreservesCreatorHeldOutput) {
  auto program = FusionProgram();
  auto middle = program_body_fixture::PointKernel();
  middle.execution_node_name = "unconnected_middle";
  program.main.kernels.push_back(middle);
  ProgramStep step;
  step.kernel_index = 2U;
  program.main.regions[0].steps.insert(program.main.regions[0].steps.begin() + 1U, step);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_NE(GeneratedText(result).find("gert::Chain local_chain_1{};"), std::string::npos);
  program.main.kernels[0] = ShapeIdentityProducer();
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_EQ(GeneratedText(result).find("gert::Chain local_chain_1{};"), std::string::npos);
  EXPECT_NE(GeneratedText(result).find("&builtin::InitLightweightIdentityOutput"), std::string::npos);
  EXPECT_NE(GeneratedText(result).find("main_fused_r0_s0"), std::string::npos);
}

TEST(ProgramCodegenCoverage, RejectsUncollectedOperationBeforeProducingArtifacts) {
  auto program = FusionProgram();
  program.main.kernels[0].code_builder = KernelCodeBuilderFactory::GetInstance().Create("CalcTensorSizeFromShape");
  ProgramBodyCodegenResult result;
  EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_TRUE(result.artifacts.empty());
}

class FixedKernelDescription final : public KernelCodeBuilder {
 public:
  explicit FixedKernelDescription(CodegenKernelDesc desc) : desc_(std::move(desc)) {}
  ge::graphStatus Collect(const KernelCollectContext &, KernelProgramInfo &) override {
    return ge::GRAPH_PARAM_INVALID;
  }
  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    desc = desc_;
    return ge::GRAPH_SUCCESS;
  }

 private:
  CodegenKernelDesc desc_;
};

ProgramInfo PrivateResolverProgram(CodegenKernelDesc &desc) {
  auto program = program_body_fixture::RegistryBindingProgram(false);
  program.chains.push_back({2U, ChainSourceKind::kKernelOutput});
  program.chains.push_back({3U, ChainSourceKind::kKernelPrivate});
  const auto builder = CreateCacheableResolveFuncHandleCodeBuilder(3U, 0U, 0U, 0U, 0U, 2U, false);
  EXPECT_EQ(builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
  program.main.kernels.clear();
  KernelProgramInfo kernel;
  kernel.execution_node_name = "private_resolve";
  kernel.kernel_type = "ResolveKernelFuncHandle";
  kernel.impl_type = KernelImplType::kCodegenImpl;
  kernel.code_builder = builder;
  program.main.kernels.push_back(std::move(kernel));
  program.main.regions[0U].steps.resize(1U);
  program.main.regions[0U].steps[0U].kernel_index = 0U;
  return program;
}

TEST(ProgramCodegenCoverage, RejectsPrivateChainsInOrdinaryOrAmbiguousArgumentShapes) {
  for (size_t mode = 0U; mode < 11U; ++mode) {
    SCOPED_TRACE(mode);
    CodegenKernelDesc desc;
    auto program = PrivateResolverProgram(desc);
    if (mode == 0U) {
      auto point = program_body_fixture::PointKernel({0U}, {3U});
      ASSERT_EQ(point.code_builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
    } else if (mode == 1U) {
      desc.chains[5U] = 2U;
    } else if (mode == 2U) {
      desc.const_args.clear();
    } else if (mode == 3U) {
      desc.pass_chains_as_pairs = true;
    } else if (mode == 4U) {
      desc.needs_runtime = true;
    } else if (mode == 5U) {
      desc.needs_padding = true;
    } else if (mode == 6U) {
      desc.const_args = {uint32_t{0U}};
    } else if (mode == 7U) {
      desc.chains.pop_back();
    } else if (mode == 8U) {
      desc.chains[0U] = 3U;
    } else if (mode == 9U) {
      desc.requirements = {};
    } else {
      desc.helper = "NotResolver";
    }
    program.main.kernels[0U].code_builder = std::make_shared<FixedKernelDescription>(std::move(desc));
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, RejectsPrivateCacheUseOutsideOneMainKernel) {
  for (size_t mode = 0U; mode < 3U; ++mode) {
    CodegenKernelDesc desc;
    auto program = PrivateResolverProgram(desc);
    if (mode < 2U) {
      auto &phase = mode == 0U ? program.init : program.deinit;
      phase = program.main;
      program.main.kernels.clear();
      program.main.regions[0U].steps.clear();
    } else {
      program.main.kernels.push_back(program.main.kernels.front());
      auto step = program.main.regions[0U].steps.front();
      step.kernel_index = 1U;
      program.main.regions[0U].steps.push_back(step);
    }
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, RejectsInvalidDescriptionAndBindingBeforePublishingArtifacts) {
  auto point = program_body_fixture::PointKernel({0U}, {2U});
  CodegenKernelDesc desc;
  ASSERT_EQ(point.code_builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
  auto bad_policy = desc;
  bad_policy.return_policy = static_cast<KernelReturnPolicy>(99);
  auto bad_chain = desc;
  bad_chain.chains[1U] = 3U;
  auto missing_key = desc;
  missing_key.helper.clear();
  auto bad_cache = desc;
  bad_cache.chains[0U] = UINT32_MAX;
  auto bad_arity = desc;
  bad_arity.chains.pop_back();
  for (const auto &invalid : {bad_policy, bad_chain, missing_key, bad_cache, bad_arity}) {
    auto program = FusionProgram();
    program.main.kernels[0U].code_builder = std::make_shared<FixedKernelDescription>(invalid);
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, RejectsInvalidStaticRequirementsWithoutArtifacts) {
  auto point = program_body_fixture::PointKernel({0U}, {2U});
  CodegenKernelDesc desc;
  ASSERT_EQ(point.code_builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
  constexpr KernelSourceRequirement invalid_requirements[] = {
      RequireRuntimeAsset("runtime/kernel/missing.h"),
      RequireRuntimeAsset("runtime/om2_dyn_runtime.cc"),
      RequireRuntimeAsset("runtime/om2_dyn_runtime_detail.h"),
      RequireModelAsset("runtime/om2_dyn_program_body_base.h"),
      RequireModelAsset("runtime/om2_dyn_runtime_internal.h"),
      RequireModelAsset("runtime/multithread/om2_dyn_program_body_mt.h"),
      RequireModelAsset("runtime/kernel/om2_dyn_memory.h"),
      RequireRuntimeAsset("runtime/kernel/om2_dyn_calc_tensor_size.h"),
      RequireRuntimeAsset("runtime/om2_dyn_runtime.cc.in"),
      {KernelSourceAction::kDefine, KernelTranslationUnit::kModel, "OM2_TEST_INVALID_MODEL_DEFINE", "1"}};
  for (const auto &requirement : invalid_requirements) {
    auto program = FusionProgram();
    auto invalid = desc;
    invalid.requirements = {&requirement, 1U};
    program.main.kernels[0U].code_builder = std::make_shared<FixedKernelDescription>(invalid);
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, RejectsConflictingStaticRequirementsWithoutArtifacts) {
  constexpr KernelSourceRequirement define_conflict[] = {RequireRuntimeDefine("OM2_RUNTIME_FREE_BATCH"),
                                                         RequireRuntimeDefine("OM2_RUNTIME_FREE_BATCH", "0")};
  auto invalid_asset = RequireModelAsset("runtime/kernel/om2_dyn_calc_tensor_size.h");
  invalid_asset.content = "not_source";
  const KernelSourceRequirement asset_conflict[] = {RequireModelAsset("runtime/kernel/om2_dyn_calc_tensor_size.h"),
                                                    invalid_asset};
  auto point = program_body_fixture::PointKernel({0U}, {2U});
  CodegenKernelDesc desc;
  ASSERT_EQ(point.code_builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
  for (const auto requirements : {Require(asset_conflict), Require(define_conflict)}) {
    desc.requirements = requirements;
    auto program = FusionProgram();
    program.main.kernels[0U].code_builder = std::make_shared<FixedKernelDescription>(desc);
    ProgramBodyCodegenResult result;
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, KernelRendererUsesOnlyBoundedNormalizedOperands) {
  auto point = program_body_fixture::PointKernel({91U}, {92U});
  CodegenKernelDesc desc;
  ASSERT_EQ(point.code_builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
  EXPECT_EQ(RenderKernelCall(desc, {"left", "right"}), "    PointLightweightFromInputs({{&left, &right}});\n");
  EXPECT_TRUE(RenderKernelCall(desc, {"left"}).empty());
  desc.chains[0U] = UINT32_MAX;
  EXPECT_FALSE(IsValidKernelDesc(desc));
  EXPECT_TRUE(RenderKernelCall(desc, {"left", "right"}).empty());
}

TEST(ProgramCodegenCoverage, SharedHeaderRetainsAllocRollbackAndIndependentFreeRequirements) {
  RuntimeSourceRequirements requirements;
  GeneratedProgramSources sources;
  for (const auto &builder : {CreateAllocBatchHbmCodeBuilder(0U, 1U, 2U), CreateFreeMemoryCodeBuilder(2U)}) {
    CodegenKernelDesc desc;
    ASSERT_EQ(builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(requirements.Add(desc.requirements));
    ASSERT_TRUE(requirements.Add(desc.requirements));
  }
  const auto output = CreateEmptyBatchHbmOutputCodeBuilder(2U)->GetOutputInitSpec();
  ASSERT_NE(output.initializer, nullptr);
  ASSERT_TRUE(requirements.Add(output.initializer->requirements));
  ASSERT_TRUE(requirements.Finalize(sources, "model.cpp"));
  EXPECT_NE(requirements.RuntimeDefines().find("#define OM2_RUNTIME_FREE_BATCH 1"), std::string::npos);
  EXPECT_NE(requirements.RuntimeDefines().find("#define OM2_RUNTIME_FREE_MEMORY 1"), std::string::npos);
  EXPECT_EQ(requirements.RuntimeDefines().find("OM2_RUNTIME_EMPTY_BATCH"), std::string::npos);
  EXPECT_EQ(output.initializer->symbol, "InitEmptyBatchHbmOutput");
  const auto memory = std::find_if(sources.Files().begin(), sources.Files().end(),
                                   [](const auto &asset) { return asset.path == "runtime/kernel/om2_dyn_memory.h"; });
  ASSERT_NE(memory, sources.Files().end());
  EXPECT_NE(memory->View().find("InitEmptyBatchHbmOutput("), std::string_view::npos);
  EXPECT_NE(memory->View().find("OM2_PRIVATE int32_t AllocLightweightBatchHbm("), std::string_view::npos);
  EXPECT_NE(memory->View().find("OM2_PRIVATE int32_t FreeLightweightMemory("), std::string_view::npos);
  EXPECT_NE(memory->View().find("FreeLightweightBatchHbm(addrs_chain)"), std::string_view::npos);
  EXPECT_EQ(std::count_if(sources.Files().begin(), sources.Files().end(),
                          [](const auto &asset) { return asset.path == "runtime/kernel/om2_dyn_memory.h"; }),
            1);
}

TEST(ProgramCodegenCoverage, DifferentRequirementsOnOneFileDoNotDuplicateHeadersOrHideDefines) {
  constexpr KernelSourceRequirement first[] = {RequireModelAsset("runtime/kernel/om2_dyn_calc_tensor_size.h"),
                                               RequireRuntimeDefine("OM2_RUNTIME_FREE_BATCH")};
  constexpr KernelSourceRequirement second[] = {RequireModelAsset("runtime/kernel/om2_dyn_calc_tensor_size.h"),
                                                RequireRuntimeDefine("OM2_RUNTIME_FREE_MEMORY")};
  RuntimeSourceRequirements requirements;
  GeneratedProgramSources sources;
  ASSERT_TRUE(requirements.Add(Require(first)));
  ASSERT_TRUE(requirements.Add(Require(second)));
  ASSERT_TRUE(requirements.Finalize(sources, "model.cpp"));
  const std::string include = "#include \"runtime/kernel/om2_dyn_calc_tensor_size.h\"";
  const auto offset = sources.Includes(SourceIncludeStage::kModelKernel).find(include);
  ASSERT_NE(offset, std::string::npos);
  EXPECT_EQ(sources.Includes(SourceIncludeStage::kModelKernel).find(include, offset + include.size()),
            std::string::npos);
  EXPECT_NE(requirements.RuntimeDefines().find("#define OM2_RUNTIME_FREE_BATCH 1"), std::string::npos);
  EXPECT_NE(requirements.RuntimeDefines().find("#define OM2_RUNTIME_FREE_MEMORY 1"), std::string::npos);
  const auto calc = std::find_if(sources.Files().begin(), sources.Files().end(), [](const auto &asset) {
    return asset.path == "runtime/kernel/om2_dyn_calc_tensor_size.h";
  });
  ASSERT_NE(calc, sources.Files().end());
  EXPECT_NE(calc->View().find("#include \"graph/utils/type_utils.h\""), std::string_view::npos);
  EXPECT_EQ(calc->View().find("\n#if "), std::string_view::npos);
  EXPECT_EQ(std::count_if(sources.Files().begin(), sources.Files().end(),
                          [](const auto &asset) { return asset.path == "runtime/kernel/om2_dyn_calc_tensor_size.h"; }),
            1);
}

void AddResolvePair(codegen_detail::DynamicProgramModel &model, uint32_t first, uint32_t second, uint32_t base,
                    std::set<uint32_t> locals = {}) {
  codegen_detail::FusedGroupInfo group;
  group.fused_dispatch_index =
      codegen_detail::kFusedDispatchBase + static_cast<uint32_t>(model.main_fused_groups.size());
  group.group_name = "pair_" + std::to_string(model.main_fused_groups.size());
  group.localized_chains = std::move(locals);
  for (const auto slot : {first, second}) {
    codegen_detail::DynamicKernelCodegenInfo kernel{};
    kernel.impl_type = KernelImplType::kCodegenImpl;
    const auto builder =
        CreateCacheableResolveFuncHandleCodeBuilder(slot, base, base + 1U, base + 2U, base + 3U, base + 4U, true);
    ASSERT_EQ(builder->DescribeKernel(kernel.description), ge::GRAPH_SUCCESS);
    const auto index = static_cast<uint32_t>(model.main.size());
    group.kernel_indexes.push_back(index);
    model.main_fused_member_kernels.insert(index);
    model.main.push_back(std::move(kernel));
  }
  model.main_fused_groups.push_back(std::move(group));
}

TEST(ProgramCodegenCoverage, SharedExecutionKeyPreservesCacheAliasesAndLocalGlobalPositions) {
  codegen_detail::DynamicProgramModel model;
  model.chains.resize(14U);
  model.graph_chain_count = 10U;
  ASSERT_NO_FATAL_FAILURE(AddResolvePair(model, 10U, 10U, 0U));
  ASSERT_NO_FATAL_FAILURE(AddResolvePair(model, 12U, 12U, 5U));
  ASSERT_NO_FATAL_FAILURE(AddResolvePair(model, 12U, 13U, 0U));
  ASSERT_NO_FATAL_FAILURE(AddResolvePair(model, 11U, 11U, 0U, {4U}));
  codegen_detail::BuildSharedExecPlan(model);
  ASSERT_TRUE(model.codegen_valid);
  ASSERT_EQ(model.exec_calls.size(), 4U);
  ASSERT_EQ(model.shared_bodies.size(), 3U);
  EXPECT_EQ(model.exec_calls[0U].body, model.exec_calls[1U].body);
  EXPECT_NE(model.exec_calls[0U].body, model.exec_calls[2U].body);
  EXPECT_NE(model.exec_calls[0U].body, model.exec_calls[3U].body);
  EXPECT_EQ(model.exec_calls[1U].chain_ids, (std::vector<uint32_t>{5U, 6U, 7U, 8U, 9U, 12U}));
  EXPECT_EQ(model.exec_calls[2U].chain_ids, (std::vector<uint32_t>{0U, 1U, 2U, 3U, 4U, 12U, 13U}));
  codegen_detail::SharedPlanData shared;
  EXPECT_NE(codegen_detail::EmitViewExecBindings(model, "", true, shared).find("local_chain_4"), std::string::npos);
}

TEST(ProgramCodegenCoverage, SharedExecutionKeyKeepsStaticParameterBoundaries) {
  codegen_detail::DynamicProgramModel model;
  model.chains.resize(2U);
  const std::vector<std::vector<std::string>> parameters{{"a", "bc"}, {"ab", "c"}, {"a", "bc"}};
  for (const auto &item : parameters) {
    const auto point = program_body_fixture::PointKernel({0U}, {1U});
    codegen_detail::DynamicKernelCodegenInfo kernel{};
    kernel.impl_type = KernelImplType::kCodegenImpl;
    ASSERT_EQ(point.code_builder->DescribeKernel(kernel.description), ge::GRAPH_SUCCESS);
    kernel.description.const_args.clear();
    for (const auto &value : item) {
      kernel.description.const_args.push_back(value);
    }
    model.main.push_back(std::move(kernel));
  }
  codegen_detail::BuildSharedExecPlan(model);
  ASSERT_TRUE(model.codegen_valid);
  ASSERT_EQ(model.exec_calls.size(), 3U);
  ASSERT_EQ(model.shared_bodies.size(), 2U);
  EXPECT_EQ(model.exec_calls[0U].body, model.exec_calls[2U].body);
  EXPECT_NE(model.exec_calls[0U].body, model.exec_calls[1U].body);
}

TEST(ProgramCodegenCoverage, DebugDumpPreservesControlledRelativeDirectoriesAndRejectsTraversal) {
  char directory[] = "/tmp/om2-relative-dump-XXXXXX";
  ASSERT_NE(mkdtemp(directory), nullptr);
  GE_MAKE_GUARD(remove_dump, [&directory]() { std::filesystem::remove_all(directory); });
  ge::om2_test::ScopedEnvVar dump("GE_OM2_DEBUG_DUMP_ROOT", directory);
  auto option = CoverageOptions();
  option.model_name = ".";
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(ConstantProgram(), option, result), ge::SUCCESS);
  const auto root = std::filesystem::path(directory) / "unknown";
  EXPECT_TRUE(std::filesystem::exists(root / "runtime/om2_dyn_runtime_api.h"));
  EXPECT_TRUE(std::filesystem::exists(root / "register/kernel_registry.h"));
  EXPECT_FALSE(std::filesystem::exists(root / "runtime_om2_dyn_runtime_api.h"));
  option.source_file_name = "../escape.cpp";
  ASSERT_EQ(ProgramBodyCodegen().Generate(ConstantProgram(), option, result), ge::SUCCESS);
  EXPECT_FALSE(std::filesystem::exists(std::filesystem::path(directory) / "escape.cpp"));
}

TEST(ProgramCodegenCoverage, SharesAbsoluteRenumberingsButSeparatesAliasesAndSanitizesExecCallComments) {
  auto program = FusionProgram();
  program.main.kernels[0U] = program_body_fixture::PointKernel({0U}, {1U});
  program.main.kernels[1U] = program_body_fixture::PointKernel({1U}, {2U});
  program.main.kernels[0U].execution_node_name = "first\r\nlast\\";
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  auto text = GeneratedText(result);
  EXPECT_NE(text.find("static ge::graphStatus Exec_PointFromInputs("), std::string::npos);
  EXPECT_EQ(text.find("Exec_PointFromInputs_2"), std::string::npos);
  EXPECT_NE(text.find("std::array<DirectImplDef, 2U>"), std::string::npos);
  EXPECT_EQ(text.find("body 0: first\r\n"), std::string::npos);
  EXPECT_NE(text.find("first\\r\\nlast\\\\."), std::string::npos);
  program.main.kernels[1U] = program_body_fixture::PointKernel({2U}, {2U});
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  text = GeneratedText(result);
  EXPECT_NE(text.find("Exec_PointFromInputs_2"), std::string::npos);
}

TEST(ProgramCodegenCoverage, FusedDefinitionsPreserveEscapedMemberOrderAndBindingLabels) {
  auto program = FusionProgram();
  program.main.kernels[0U].execution_node_name = "first\r\nlast\\";
  program.main.kernels[1U].execution_node_name = "second\\suffix\\";
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  const auto first = text.find(R"("first\r\nlast\\",)");
  const auto second = text.find(R"("second\\suffix\\",)");
  ASSERT_NE(first, std::string::npos);
  ASSERT_NE(second, std::string::npos);
  EXPECT_LT(first, second);
  EXPECT_NE(text.find("main_fused_r0_s0 -> Exec_Fused2_PointFromInputs."), std::string::npos);
  EXPECT_NE(text.find("local_chain_1"), std::string::npos);
  EXPECT_EQ(text.find("// member "), std::string::npos);
}

TEST(ProgramCodegenCoverage, KeepsSharedIntermediateGlobal) {
  auto program = FusionProgram();
  program.main.kernels[1] = program_body_fixture::PointKernel({0U, 0U}, {2U, 2U});
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_EQ(text.find("gert::Chain local_chain_1{};"), std::string::npos);
  EXPECT_NE(text.find("PointLightweightFromInputs"), std::string::npos);
}

TEST(ProgramCodegenCoverage, EmitsMultithreadPlanForDependentOwnKernels) {
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
  auto option = CoverageOptions();
  option.reserved_thread_num = 256U;  // The compile-time slot is ignored.
  ProgramBodyCodegenResult result;
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("multithread::MultiThreadScheduleDesc kMultiThreadScheduleDesc"), std::string::npos);
  EXPECT_EQ(text.find("kMainWorkerCount"), std::string::npos);
  EXPECT_EQ(text.find("ScheduleRow{ScheduleOp::"), std::string::npos);
  for (const size_t n : {2U, 3U}) {
    ::om2::multithread::MultiThreadSchedule schedule;
    ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(program, n, schedule));
    ASSERT_EQ(schedule.worker_types.size(), n);
    EXPECT_EQ(std::count_if(schedule.rows.begin(), schedule.rows.end(),
                            [](const auto &row) { return row.op == ::om2::multithread::ScheduleOp::kRunKernelImpl; }),
              2);
  }
}

TEST(ProgramCodegenCoverage, PublishesObservedWorkerTailAndKeepsItsOutputGlobal) {
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
  program.chains.push_back({3U, ChainSourceKind::kKernelOutput});
  program.main.kernels[1U] = program_body_fixture::PointKernel({0U}, {3U});
  auto next = program_body_fixture::PointKernel({3U}, {2U});
  next.execution_node_name = "root_after_fusion";
  auto observer = program_body_fixture::PointKernel();
  observer.execution_node_name = "cross_lane_observer";
  observer.kernel_type = "AllocMemHbm";
  program.main.kernels.push_back(std::move(next));
  program.main.kernels.push_back(std::move(observer));
  for (const uint32_t kernel_index : {2U, 3U}) {
    ProgramStep step;
    step.kernel_index = kernel_index;
    program.main.regions[0U].steps.push_back(step);
  }
  program.main.kernel_dependencies.insert(program.main.kernel_dependencies.end(), {{1U, 2U}, {1U, 3U}});

  auto option = CoverageOptions();
  option.reserved_thread_num = 3U;
  ProgramBodyCodegenResult result;
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_EQ(text.find("main_fused_w"), std::string::npos);
  EXPECT_EQ(text.find("local_chain_"), std::string::npos);
  ::om2::multithread::MultiThreadSchedule schedule;
  ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(program, 3U, schedule));
  EXPECT_TRUE(std::any_of(schedule.rows.begin(), schedule.rows.end(), [](const auto &row) {
    return row.op == ::om2::multithread::ScheduleOp::kRunKernelImpl && row.a == 1U && row.c != 0U;
  }));
  EXPECT_TRUE(std::any_of(schedule.rows.begin(), schedule.rows.end(), [](const auto &row) {
    return row.op == ::om2::multithread::ScheduleOp::kWait && row.a == 2U && row.b == 2U;
  }));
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
  ProgramBodyCodegenResult serial, dual;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, option, serial), ge::SUCCESS);
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, option, dual), ge::SUCCESS);
  EXPECT_EQ(GeneratedText(serial).find("#define OM2_RUNTIME_HAS_MT 1"), std::string::npos);
  EXPECT_NE(GeneratedText(dual).find("#define OM2_RUNTIME_HAS_MT 1"), std::string::npos);
  for (const size_t n : {2U, 3U}) {
    ::om2::multithread::MultiThreadSchedule schedule;
    ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(program, n, schedule));
    EXPECT_TRUE(schedule.RequiresSubmissionWait());
    EXPECT_TRUE(std::any_of(schedule.rows.begin(), schedule.rows.end(), [](const auto &row) {
      return row.op == ::om2::multithread::ScheduleOp::kRunKernel && row.a == 1U && row.b != 0U;
    }));
  }
}

TEST(ProgramCodegenCoverage, EmitsBinaryBindingsAndOrdersRuntimeSlotsBySourceIndex) {
  auto program = ConstantProgram();
  program.chains = {
      {0U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kStream, 1},
      {1U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kStream, 0},
      {2U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kBinary, 0},
      {3U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kGeKernelBinary, 0}};
  program.binary_resource_keys = {{2U, "aicore\"binary"}, {3U, "ge_binary"}};
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("uint32_t kSharedArray0[] = {1U, 0U, };"), std::string::npos);
  EXPECT_NE(text.find("{2U, \"aicore\\\"binary\", false}"), std::string::npos);
  EXPECT_NE(text.find("{3U, \"ge_binary\", true}"), std::string::npos);
  EXPECT_NE(text.find("#include \"graph/op_kernel_bin.h\""), std::string::npos);
}

TEST(ProgramCodegenCoverage, RejectsMissingOptionsCorruptResourcesAndMismatchedModelIo) {
  const std::vector<std::string ProgramBodyCodegenOption::*> fields = {&ProgramBodyCodegenOption::model_name,
                                                                       &ProgramBodyCodegenOption::source_file_name,
                                                                       &ProgramBodyCodegenOption::makefile_file_name};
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

TEST(ProgramCodegenCoverage, RejectsResourceStringWithoutTerminatingNul) {
  auto program = ConstantProgram();
  bg::BufferPool strings;
  const char valid[] = "kernel";
  strings.AddBuf(reinterpret_cast<const uint8_t *>(valid), sizeof(valid));
  program.resources.buffer = program_body_fixture::SerializePool(strings);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  bg::BufferPool invalid_strings;
  invalid_strings.AddBuf(reinterpret_cast<const uint8_t *>(valid), sizeof(valid) - 1U);
  program.resources.buffer = program_body_fixture::SerializePool(invalid_strings);
  result.artifacts.resize(1U);
  EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_TRUE(result.artifacts.empty());
}

TEST(ProgramCodegenCoverage, RejectsKernelExtendStringIndicesOutsideResourceBuffer) {
  auto program = ConstantProgram();
  bg::BufferPool strings;
  const auto name = strings.AddStr("kernel");
  program.resources.buffer = program_body_fixture::SerializePool(strings);
  std::array<uint8_t, sizeof(KernelExtendInfo)> bytes{};
  bg::BufferPool kernels;
  const auto id = kernels.AddBuf(bytes.data(), bytes.size());
  program.resources.kernel_extend_infos = program_body_fixture::SerializePool(kernels);
  auto *kernel =
      reinterpret_cast<ContinuousBuffer *>(program.resources.kernel_extend_infos.data())->Get<KernelExtendInfo>(id);
  ASSERT_NE(kernel, nullptr);
  const auto *valid_index = reinterpret_cast<const char *>(name);
  const auto *bad_index = reinterpret_cast<const char *>(name + 1U);
  kernel->SetKernelName(valid_index);
  kernel->SetKernelType(valid_index);
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  for (bool invalid_name : {true, false}) {
    SCOPED_TRACE(invalid_name);
    kernel->SetKernelName(invalid_name ? bad_index : valid_index);
    kernel->SetKernelType(invalid_name ? valid_index : bad_index);
    result.artifacts.resize(1U);
    EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    EXPECT_TRUE(result.artifacts.empty());
  }
}

TEST(ProgramCodegenCoverage, PreservesCrossWorkerDependencyWaitsWithoutLocalizingChain) {
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
  ProgramBodyCodegenResult result;
  ASSERT_EQ(program_body_fixture::GenerateLoadFixture(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_EQ(text.find("gert::Chain local_chain_1{};"), std::string::npos);
  EXPECT_EQ(text.find("kMainWorkerCount"), std::string::npos);
  EXPECT_NE(text.find("WaitLaneProgress"), std::string::npos);
  for (const size_t n : {2U, 3U, 4U}) {
    ::om2::multithread::MultiThreadSchedule schedule;
    ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(program, n, schedule));
    ASSERT_EQ(schedule.worker_types.size(), n);
    EXPECT_EQ(std::any_of(schedule.rows.begin(), schedule.rows.end(),
                          [](const auto &row) { return row.op == ::om2::multithread::ScheduleOp::kWait; }),
              n > 3U);  // With N2/N3 both NORMAL kernels share one lane.

    EXPECT_EQ(std::count_if(schedule.rows.begin(), schedule.rows.end(),
                            [](const auto &row) { return row.op == ::om2::multithread::ScheduleOp::kRunKernelImpl; }),
              2);
  }
}

TEST(ProgramCodegenCoverage, EmitsOutputCreationAndRejectsMissingCodeBuilder) {
  auto program = FusionProgram();
  program.main.kernels[0] = ShapeIdentityProducer();
  program.main.kernels[1].output_policy = OutputCreatePolicy::kOutputsCreator;
  program.main.kernels[1].impl_type = KernelImplType::kRunFuncImpl;
  program.main.kernels[1].kernel_type = "NoOp";
  program.main.kernels[1].code_builder.reset();
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{}).Run(program), ge::SUCCESS);
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("&builtin::InitLightweightIdentityOutput"), std::string::npos);
  EXPECT_EQ(text.find("{0U, true, false, 1U, 0U, 0U}"), std::string::npos);
  EXPECT_NE(text.find("kRunFuncImpl, kOutputsCreator"), std::string::npos);
  EXPECT_NE(text.find("{1U, true, 0U, 0U}"), std::string::npos);
  EXPECT_EQ(text.find("gert::Chain local_chain_1{};"), std::string::npos);
  program.main.kernels[0].code_builder.reset();
  EXPECT_NE(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  EXPECT_TRUE(result.artifacts.empty());
}

ProgramInfo IslandProgram() {
  auto program = FusionProgram();
  program.main.plan_type = ProgramPlanType::kStructuredTopological;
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
  program.main.regions = {{{step}}, {steps}};
  return program;
}

TEST(ProgramCodegenCoverage, KeepsSerialFusedIfIslandAndMaterializesUnfusedMtRows) {
  ProgramVariants variants;
  variants.serial = IslandProgram();
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{ProgramOptimizeMode::kSerial}).Run(variants.serial), ge::SUCCESS);
  ASSERT_EQ(ProgramOptimizer(ProgramOptimizeOption{ProgramOptimizeMode::kMultithread}).Run(*variants.multithread),
            ge::SUCCESS);
  ProgramVariantsCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, CoverageOptions(), result), ge::SUCCESS);
  const auto text = GeneratedText(result);
  EXPECT_NE(text.find("switch (chains_[1U].GetValue<uint32_t>())"), std::string::npos);
  EXPECT_NE(text.find("gert::Chain local_chain_1{};"), std::string::npos);
  EXPECT_EQ(text.find("main_fused_w"), std::string::npos);
  for (const size_t n : {2U, 3U}) {
    ::om2::multithread::MultiThreadSchedule schedule;
    ASSERT_TRUE(program_body_fixture::BuildFixtureSchedule(*variants.multithread, n, schedule));
    EXPECT_TRUE(std::any_of(schedule.rows.begin(), schedule.rows.end(),
                            [](const auto &row) { return row.op == ::om2::multithread::ScheduleOp::kRunIsland; }));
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

TEST(ProgramCodegenCoverage, RejectsNonContiguousModelIoIndicesWithoutArtifacts) {
  auto program = ConstantProgram();
  ModelIoEntry entry;
  entry.name = "io";
  entry.desc = ge::GeTensorDesc(ge::GeShape({1}), ge::FORMAT_ND, ge::DT_FLOAT);
  bg::BufferPool model;
  bg::BufferPool::BufId id = 0U;
  ASSERT_EQ(BuildModelDescBuffer({entry}, {entry}, {}, model, id), ge::GRAPH_SUCCESS);
  program.resources.model_desc = program_body_fixture::SerializePool(model);
  program.chains = {{0U, ChainSourceKind::kModelInput, ChainBindingPhase::kNone, ChainBindingKind::kNone, 0},
                    {1U, ChainSourceKind::kModelOutput, ChainBindingPhase::kNone, ChainBindingKind::kNone, 0}};
  ProgramBodyCodegenResult result;
  ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
  ASSERT_FALSE(result.artifacts.empty());
  for (const auto chain : {0U, 1U}) {
    for (const auto index : {-1, 1}) {
      auto invalid = program;
      invalid.chains[chain].source_index = index;
      result.artifacts.resize(1U);
      EXPECT_NE(ProgramBodyCodegen().Generate(invalid, CoverageOptions(), result), ge::SUCCESS);
      EXPECT_TRUE(result.artifacts.empty()) << chain << ":" << index;
    }
  }
}

TEST(ProgramCodegenCoverage, RejectsInvalidRegisteredKernelPortsInEveryPhase) {
  for (const auto phase : {0U, 1U, 2U}) {
    auto program = ConstantProgram();
    ProgramBlock *blocks[] = {&program.init, &program.main, &program.deinit};
    KernelProgramInfo kernel;
    kernel.kernel_type = "NoOp";
    kernel.execution_node_name = "port_boundary";
    kernel.impl_type = KernelImplType::kRunFuncImpl;
    kernel.inputs = {{0U, Om2ValueType::kVoidPtr}};
    kernel.outputs = {{0U, Om2ValueType::kVoidPtr}};
    blocks[phase]->kernels.push_back(kernel);
    ProgramBodyCodegenResult result;
    ASSERT_EQ(ProgramBodyCodegen().Generate(program, CoverageOptions(), result), ge::SUCCESS);
    ASSERT_FALSE(result.artifacts.empty());
    for (const auto input : {true, false}) {
      auto invalid = program;
      ProgramBlock *invalid_blocks[] = {&invalid.init, &invalid.main, &invalid.deinit};
      auto &ports = input ? invalid_blocks[phase]->kernels[0].inputs : invalid_blocks[phase]->kernels[0].outputs;
      ports[0].chain_index = static_cast<uint32_t>(program.chains.size());
      result.artifacts.resize(1U);
      EXPECT_NE(ProgramBodyCodegen().Generate(invalid, CoverageOptions(), result), ge::SUCCESS);
      EXPECT_TRUE(result.artifacts.empty()) << phase << ":" << input;
    }
  }
}
TEST(ProgramCodegenCoverage, FileListOwnsGeneratedBodiesAndBorrowsStaticAssetsAcrossMoves) {
  GeneratedProgramSources sources;
  constexpr std::string_view borrowed = "borrowed source";
  ASSERT_TRUE(sources.Add("borrowed.h", GeneratedFileRole::kHeader, borrowed));
  ASSERT_TRUE(sources.Add("short.h", GeneratedFileRole::kHeader, std::string("short")));
  for (size_t index = 0U; index < 32U; ++index) {
    ASSERT_TRUE(sources.Add(std::to_string(index) + ".h", GeneratedFileRole::kHeader, std::string(100U, 'x')));
  }
  auto moved = std::move(sources);
  ASSERT_TRUE(moved.IsComplete());
  ASSERT_NE(moved.Find("borrowed.h"), nullptr);
  EXPECT_EQ(moved.Find("borrowed.h")->View().data(), borrowed.data());
  EXPECT_EQ(moved.Find("short.h")->View(), "short");
  EXPECT_FALSE(moved.Add("short.h", GeneratedFileRole::kHeader, borrowed));
  EXPECT_FALSE(moved.SetBody("absent.h", "invalid"));
  EXPECT_FALSE(moved.SetBody("short.h", ""));
  EXPECT_EQ(moved.Find("short.h")->View(), "short");
}

TEST(ProgramCodegenCoverage, FileListSeparatesIncludeStagesAndRejectsIncompleteBodies) {
  GeneratedProgramSources sources;
  ASSERT_TRUE(
      sources.Add("first.h", GeneratedFileRole::kHeader, std::string_view("first"), SourceIncludeStage::kModelKernel));
  ASSERT_TRUE(sources.Add("second.h", GeneratedFileRole::kHeader, std::string_view("second"),
                          SourceIncludeStage::kRuntimeInitKernel));
  ASSERT_TRUE(
      sources.Add("third.h", GeneratedFileRole::kHeader, std::string_view("third"), SourceIncludeStage::kModelKernel));
  ASSERT_TRUE(sources.Add("main.cpp", GeneratedFileRole::kModelSource, std::string_view{}));
  EXPECT_FALSE(sources.IsComplete());
  EXPECT_TRUE(sources.Includes(SourceIncludeStage::kNone).empty());
  EXPECT_EQ(sources.Includes(SourceIncludeStage::kModelKernel), "#include \"first.h\"\n#include \"third.h\"\n");
  EXPECT_EQ(sources.Includes(SourceIncludeStage::kRuntimeInitKernel), "#include \"second.h\"\n");
  EXPECT_FALSE(sources.Add("bad.cpp", GeneratedFileRole::kModelSource, std::string_view("body"),
                           SourceIncludeStage::kModelKernel));
  ASSERT_TRUE(sources.SetBody("main.cpp", "body"));
  EXPECT_TRUE(sources.IsComplete());
}

TEST(ProgramCodegenCoverage, FileListKeepsPackageOrderAndRequiresExactRuntimeCompileOrder) {
  RuntimeSourceRequirements requirements;
  GeneratedProgramSources sources;
  ASSERT_TRUE(requirements.Finalize(sources, "main.cpp", true));
  ASSERT_TRUE(sources.Add("om2_model_api.h", GeneratedFileRole::kHeader, std::string_view("api"),
                          SourceIncludeStage::kModelPreamble));
  const auto &files = sources.Files();
  ASSERT_EQ(files.front().path, kRuntimeInitHeader);
  ASSERT_EQ(files.back().path, "om2_model_api.h");
  EXPECT_EQ(files[files.size() - 2U].path, "main.cpp");
  EXPECT_EQ(sources.Includes(SourceIncludeStage::kModelBase),
            "#include \"runtime/multithread/om2_dyn_program_body_mt.h\"\n");
  ASSERT_FALSE(EmitDynamicMakefile("main", sources).empty());
  GeneratedProgramSources reversed;
  for (auto file = files.rbegin(); file != files.rend(); ++file) {
    ASSERT_TRUE(reversed.Add(file->path, file->role, std::string_view("body")));
  }
  EXPECT_TRUE(EmitDynamicMakefile("main", reversed).empty());
  GeneratedProgramSources missing;
  for (const auto &file : files) {
    if (file.role != GeneratedFileRole::kRuntimeSource) {
      ASSERT_TRUE(missing.Add(file.path, file.role, std::string_view("body")));
    }
  }
  EXPECT_TRUE(EmitDynamicMakefile("main", missing).empty());
}

TEST(ProgramCodegenCoverage, SerialAndDualViewsKeepSevenSourcesAndOneLoadImplementation) {
  for (const bool multithread : {false, true}) {
    SCOPED_TRACE(multithread);
    RuntimeSourceRequirements requirements;
    GeneratedProgramSources sources;
    ASSERT_TRUE(requirements.Finalize(sources, "main.cpp", multithread));
    std::vector<std::string> runtime_sources;
    for (const auto &file : sources.Files()) {
      if (file.role == GeneratedFileRole::kRuntimeSource) {
        runtime_sources.push_back(file.path);
      }
    }
    EXPECT_EQ(runtime_sources, (std::vector<std::string>{
                                   "runtime/om2_dyn_runtime.cc", "runtime/om2_dyn_kernel_context.cc",
                                   "runtime/om2_dyn_bindings.cc", "runtime/om2_dyn_constants.cc",
                                   "runtime/multithread/om2_dyn_planner.cc", "runtime/multithread/om2_dyn_load.cc"}));
    const auto *diagnostics = sources.Find("runtime/multithread/om2_dyn_load.cc");
    ASSERT_NE(diagnostics, nullptr);
    EXPECT_EQ(diagnostics->View().find("#define OM2_LOAD_HAS_MT 1") != std::string_view::npos, multithread);
    for (const auto &omitted : runtime_sources) {
      GeneratedProgramSources incomplete;
      for (const auto &file : sources.Files()) {
        if (file.path != omitted) {
          ASSERT_TRUE(incomplete.Add(file.path, file.role, file.body, file.include_stage));
        }
      }
      EXPECT_TRUE(EmitDynamicMakefile("main", incomplete).empty()) << omitted;
    }
  }
}

TEST(ProgramCodegenCoverage, DataCallRejectsInvalidIdentifiersAndOperandCounts) {
  auto point = program_body_fixture::PointKernel({0U}, {1U});
  CodegenKernelDesc desc;
  ASSERT_EQ(point.code_builder->DescribeKernel(desc), ge::GRAPH_SUCCESS);
  for (const auto *name : {"", "1Bad", "a::b", "Call()", "bad\nname", "Shape*", "Shape<T>"}) {
    auto invalid = desc;
    invalid.helper = name;
    EXPECT_FALSE(IsValidKernelDesc(invalid)) << name;
    EXPECT_TRUE(RenderKernelCall(invalid, {"left", "right"}).empty());
  }
  auto invalid = desc;
  invalid.requirements = {nullptr, 1U};
  EXPECT_FALSE(IsValidKernelDesc(invalid));
  invalid = desc;
  invalid.chains[0U] = UINT32_MAX;
  EXPECT_FALSE(IsValidKernelDesc(invalid));
  EXPECT_TRUE(RenderKernelCall(desc, {"left"}).empty());
  EXPECT_TRUE(RenderKernelCall(desc, {"left", "right", "extra"}).empty());
  EXPECT_TRUE(RenderKernelCall(desc, {"left", ""}).empty());
  desc.chains.push_back(2U);
  EXPECT_FALSE(IsValidKernelDesc(desc));
}

TEST(ProgramCodegenCoverage, DataCallKeepsTypedValuesPairOrderAndFlagsInKey) {
  CodegenKernelDesc desc;
  desc.helper = "Call";
  desc.chains = {1U, 0U, 1U, 1U};
  desc.pass_chains_as_pairs = true;
  desc.const_args = {int32_t{-1}, std::string("%n\"\n"), uint32_t{7U}, true};
  const std::string expected =
      R"call(    if (Call({{&right, &left}, {&right, &right}}, -1, "%n\"\n", 7U, true) != kOk) { return static_cast<ge::graphStatus>(kFailed); })call"
      "\n";
  EXPECT_EQ(RenderKernelCall(desc, {"right", "left", "right", "right"}), expected);
  const auto original = KernelCallKey(desc);
  auto typed = desc;
  typed.const_args[2U] = int32_t{7};
  EXPECT_NE(KernelCallKey(typed), original);
  EXPECT_FALSE(KernelNeedsSelf(desc));
  auto padding = desc;
  padding.needs_padding = true;
  EXPECT_TRUE(KernelNeedsSelf(padding));
  EXPECT_NE(KernelCallKey(padding), original);
  auto runtime = desc;
  runtime.needs_runtime = true;
  EXPECT_TRUE(KernelNeedsSelf(runtime));
  EXPECT_NE(KernelCallKey(runtime), original);
  auto pairs = desc;
  pairs.pass_chains_as_pairs = false;
  EXPECT_NE(KernelCallKey(pairs), original);
  runtime.needs_padding = true;
  const auto call = RenderKernelCall(runtime, {"right", "left", "right", "right"});
  EXPECT_NE(call.find("Call(self->runtime_, {{&right, &left}, {&right, &right}}, self->tensor_padding_size_,"),
            std::string::npos);
}

codegen_detail::DynamicKernelCodegenInfo NamedPointDescription(const std::string &name, size_t pair_count) {
  codegen_detail::DynamicKernelCodegenInfo kernel{};
  kernel.kernel_type = name;
  kernel.execution_node_name = name;
  kernel.impl_type = KernelImplType::kCodegenImpl;
  std::vector<uint32_t> inputs(pair_count, 0U), outputs(pair_count, 1U);
  auto builder = program_body_fixture::PointKernel(inputs, outputs).code_builder;
  EXPECT_EQ(builder->DescribeKernel(kernel.description), ge::GRAPH_SUCCESS);
  return kernel;
}

TEST(ProgramCodegenCoverage, SharedNamesReserveOriginalStemsAndSeparateSingleAndFusedCollisions) {
  codegen_detail::DynamicProgramModel model;
  model.chains.resize(2U);
  for (const auto *name : {"A/B", "A-B", "A_B_1", "Fused2_A/B", "???"}) {
    model.main.push_back(NamedPointDescription(name, model.main.size() + 1U));
  }
  codegen_detail::FusedGroupInfo group;
  group.kernel_indexes = {0U, 1U};
  group.group_name = "main_fused_r0_s0";
  group.fused_dispatch_index = codegen_detail::kFusedDispatchBase;
  model.main_fused_groups.push_back(group);
  codegen_detail::BuildSharedExecPlan(model);
  ASSERT_TRUE(model.codegen_valid);
  ASSERT_EQ(model.shared_bodies.size(), 6U);
  const std::vector<std::string> expected{"Exec_A_B_2",        "Exec_A_B_3",  "Exec_A_B_1",
                                          "Exec_Fused2_A_B_1", "Exec_Kernel", "Exec_Fused2_A_B_2"};
  for (size_t i = 0U; i < expected.size(); ++i) {
    EXPECT_EQ(model.shared_bodies[i].symbol, expected[i]);
  }
}

TEST(ProgramCodegenCoverage, SharesOneDirectBodyAcrossAllPhasesAndKeepsFirstSemanticAlias) {
  codegen_detail::DynamicProgramModel model;
  model.chains.resize(2U);
  model.init.push_back(NamedPointDescription("FirstAlias", 1U));
  model.main.push_back(NamedPointDescription("SecondAlias", 1U));
  model.deinit.push_back(NamedPointDescription("ThirdAlias", 1U));
  codegen_detail::BuildSharedExecPlan(model);
  ASSERT_TRUE(model.codegen_valid);
  ASSERT_EQ(model.shared_bodies.size(), 1U);
  ASSERT_EQ(model.exec_calls.size(), 3U);
  EXPECT_EQ(model.shared_bodies.front().symbol, "Exec_FirstAlias");
  EXPECT_EQ(model.init.front().exec_call_index, 0U);
  EXPECT_EQ(model.main.front().exec_call_index, 1U);
  EXPECT_EQ(model.deinit.front().exec_call_index, 2U);
  codegen_detail::SharedPlanData shared;
  const auto text = codegen_detail::EmitViewExecBindings(model, "", true, shared) + shared.MovedSource();
  EXPECT_NE(text.find("static ge::graphStatus Exec_FirstAlias(gert::KernelContext *raw)"), std::string::npos);
  EXPECT_EQ(text.find("SharedThunk"), std::string::npos);
  EXPECT_EQ(text.find("binding[0U].self"), std::string::npos);
  EXPECT_EQ(text.find("last_impl_error_"), std::string::npos);
}

ProgramInfo DecimalStatusProgram(KernelReturnPolicy policy) {
  auto program = ConstantProgram();
  program.chains[0U] = {0U, ChainSourceKind::kRuntimeBinding, ChainBindingPhase::kLoad, ChainBindingKind::kRtSession,
                        0};
  CodegenKernelDesc desc;
  desc.helper = "ReadBoundStatus";
  desc.chains = {0U};
  desc.return_policy = policy;
  desc.fusable = false;
  KernelProgramInfo kernel;
  kernel.kernel_type = "DecimalStatus";
  kernel.execution_node_name = "status%n\"node";
  kernel.impl_type = KernelImplType::kCodegenImpl;
  kernel.code_builder = std::make_shared<FixedKernelDescription>(std::move(desc));
  program.main.kernels = {kernel};
  ProgramStep step;
  step.kernel_index = 0U;
  program.main.regions[0U].steps = {step};
  return program;
}

void CheckDecimalStatusRun(GertRuntimeStub &runtime, ge::om2_test::GeneratedModelRunner &runner, char (&buffer)[32],
                           const char *value, int32_t expected, int level) {
  ASSERT_EQ(strcpy_s(buffer, sizeof(buffer), value), EOK);
  runtime.GetSlogStub().SetLevel(level);
  runtime.GetSlogStub().Clear();
  testing::internal::CaptureStderr();
  const auto ret = runner.Run(GertModelRunConfig{});
  const auto errors = testing::internal::GetCapturedStderr();
  EXPECT_EQ(ret, expected);
  const auto logs = runtime.GetSlogStub().GetLogs(DLOG_DEBUG);
  EXPECT_EQ(std::count_if(logs.begin(), logs.end(),
                          [](const auto &log) {
                            return log.content.find("[KernelTrace][End]") != std::string::npos &&
                                   log.content.find("[status%n\"node]") != std::string::npos;
                          }),
            expected == ACL_SUCCESS && level == DLOG_DEBUG ? 1 : 0);
  const std::string diagnostic = "status%n\"node failed, ret=" + std::to_string(expected);
  if (expected != ACL_SUCCESS) {
    const auto first = errors.find(diagnostic);
    ASSERT_NE(first, std::string::npos) << errors;
    EXPECT_EQ(errors.find(diagnostic, first + diagnostic.size()), std::string::npos);
  } else {
    EXPECT_EQ(errors.find("status%n\"node failed"), std::string::npos);
  }
}

class BoundStatusSoUT : public ge::om2_test::DynamicPackageTest,
                        public testing::WithParamInterface<std::pair<bool, KernelReturnPolicy>> {};
TEST_P(BoundStatusSoUT, PreservesSignedForwardErrorsAndSamplesDebugWithoutSuccessEndOnFailure) {
  // slow_test_limit = 10000
  // Compiles one real nine-TU model to exercise signed returns and recovery at both optimization levels.
  GertRuntimeStub runtime;
  const auto param = GetParam();
  const auto header = ge::EnvPath().GetAirBasePath() + "/tests/ge/ut/ge/om2/dynamic_codegen/bound_status_probe.h";
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", std::string("make -s CXXFLAGS='-std=c++17 -fPIC -") + (param.first ? "O2" : "O0") +
                              " -include \"" + header + "\"'"}});
  auto option = CoverageOptions();
  option.model_name = "decimal_status";
  option.source_file_name = "decimal_status.cpp";
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(DecimalStatusProgram(param.second), option, generated), ge::SUCCESS);
  GertModelDataFile so;
  ASSERT_EQ(
      ge::Om2Utils::CompileGeneratedCppToSo(generated.artifacts, {option.model_name, option.model_name, 0U}, so, false),
      ge::SUCCESS);
  char buffer[32] = "0";
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = buffer;
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  for (const auto level : {DLOG_ERROR, DLOG_DEBUG}) {
    runtime.GetSlogStub().SetLevel(level);
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    for (const auto error :
         {std::numeric_limits<int32_t>::min(), -456731, 456731, std::numeric_limits<int32_t>::max()}) {
      const auto value = std::to_string(error);
      ASSERT_NO_FATAL_FAILURE(
          CheckDecimalStatusRun(runtime, runner, buffer, value.c_str(),
                                param.second == KernelReturnPolicy::kForward ? error : ACL_ERROR_FAILURE, level));
    }
    ASSERT_NO_FATAL_FAILURE(CheckDecimalStatusRun(runtime, runner, buffer, "0", ACL_SUCCESS, level));
    ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}
INSTANTIATE_TEST_SUITE_P(OptimizationAndPolicy, BoundStatusSoUT,
                         testing::Values(std::make_pair(false, KernelReturnPolicy::kForward),
                                         std::make_pair(true, KernelReturnPolicy::kForward),
                                         std::make_pair(false, KernelReturnPolicy::kNormalize),
                                         std::make_pair(true, KernelReturnPolicy::kNormalize)));

TEST(ProgramCodegenCoverage, SharedPlanDataInternsCompleteDependencyContent) {
  codegen_detail::SharedPlanData shared;
  auto &serial = shared;
  auto &mt = shared;
  const auto first = serial.LeafRef("uint32_t", "1U, 2U,", 2U);
  const auto second = mt.LeafRef("uint32_t", "1U, 2U,", 2U);
  EXPECT_EQ(first, second);
  EXPECT_EQ(serial.Ref("GeneratedArrayRef<uint32_t>", first, 1U), mt.Ref("GeneratedArrayRef<uint32_t>", second, 1U));
  const auto different = mt.LeafRef("uint32_t", "2U, 1U,", 2U);
  EXPECT_NE(first, different);
  EXPECT_NE(serial.Ref("GeneratedArrayRef<uint32_t>", first, 1U), mt.Ref("GeneratedArrayRef<uint32_t>", different, 1U));
  EXPECT_NE(shared.MovedSource().find("1U, 2U,"), std::string::npos);
  EXPECT_EQ(shared.MovedSource().find("1U, 2U,", shared.MovedSource().find("1U, 2U,") + 1U), std::string::npos);
}

TEST(ProgramCodegenCoverage, SharedPlanDataKeepsTypeLengthAndStorageDistinct) {
  codegen_detail::SharedPlanData shared;
  const auto original = shared.Declare("uint32_t", "1U,", 1U);
  EXPECT_EQ(original, shared.Declare("uint32_t", "1U,", 1U));
  EXPECT_NE(original, shared.Declare("int32_t", "1U,", 1U));
  EXPECT_NE(original, shared.Declare("uint32_t", "1U,", 2U));
  EXPECT_NE(original, shared.Declare("uint32_t", "1U,", 1U, true));
  EXPECT_EQ(shared.MovedSource(),
            "const uint32_t kSharedArray0[] = {1U,};\n"
            "const int32_t kSharedArray1[] = {1U,};\n"
            "const uint32_t kSharedArray2[] = {1U,};\n"
            "const std::array<uint32_t, 1U> kSharedArray3{{1U,}};\n");
  EXPECT_TRUE(shared.LocalSource().empty());
}

TEST(ProgramCodegenCoverage, SharedInitPortsKeepOriginalLogicalOffsetsAndEmptyRanges) {
  const uint32_t prefix[] = {4U, 7U};
  const uint32_t suffix[] = {9U, 1U, 8U};
  ::om2::ProgramDef program{{suffix, 3U}, {}, {}, {}, {prefix, 2U}};
  EXPECT_EQ(program.Ports({0U, 2U}).data, prefix);
  EXPECT_EQ(program.Ports({2U, 3U}).data, suffix);
  EXPECT_EQ(program.Ports({3U, 1U})[0U], 1U);
  EXPECT_EQ(program.Ports({5U, 0U}).data, nullptr);
  EXPECT_EQ(program.Ports({5U, 0U}).size, 0U);
}

TEST(ProgramCodegenCoverage, LegacyPortStorageRetainsOneContiguousTable) {
  const uint32_t ids[] = {7U, 4U, 2U};
  const ::om2::ProgramDef program{{ids, 3U}, {}, {}, {}};
  EXPECT_EQ(program.Ports({1U, 2U}).data, ids + 1U);
  EXPECT_EQ(program.Ports({1U, 2U})[1U], 2U);
}

TEST(ProgramCodegenCoverage, PlainKernelEmissionRetainsLogicalPortsAndReadableNames) {
  codegen_detail::DynamicProgramModel model;
  model.graph_chain_count = 3U;
  codegen_detail::DynamicKernelCodegenInfo kernel{};
  kernel.execution_node_name = "name\\with\ncontrol";
  kernel.kernel_type = "SameType";
  kernel.compute_node_index = kInvalidProgramIndex;
  kernel.inputs = {2U, 1U};
  kernel.outputs = {0U};
  model.init = {kernel};
  model.main = {kernel};
  codegen_detail::SharedPlanData shared;
  codegen_detail::SharedPlanData source;
  const auto result = codegen_detail::EmitProgramInitializer(model, shared);
  ASSERT_FALSE(result.empty());
  const auto moved = shared.MovedSource();
  EXPECT_NE(moved.find("const KernelDef"), std::string::npos);
  EXPECT_NE(moved.find("SameType"), std::string::npos);
  EXPECT_NE(moved.find("name\\\\with\\ncontrol"), std::string::npos);
  EXPECT_EQ(moved.find("CompactKernelDef"), std::string::npos);
}

TEST(ProgramCodegenCoverage, EmitsNativeCustomIdentityInPlainKernelRecords) {
  for (const bool custom : {false, true}) {
    codegen_detail::DynamicProgramModel model;
    codegen_detail::DynamicKernelCodegenInfo kernel{};
    kernel.execution_node_name = "registered_name";
    kernel.kernel_type = "FreeMemory";
    kernel.compute_node_index = kInvalidProgramIndex;
    kernel.impl_type = KernelImplType::kRunFuncImpl;
    kernel.output_policy = OutputCreatePolicy::kGraphBound;
    kernel.is_custom_kernel = custom;
    model.main.push_back(kernel);
    codegen_detail::SharedPlanData wide;
    ASSERT_FALSE(codegen_detail::EmitProgramInitializer(model, wide).empty());
    EXPECT_NE((wide.MovedSource() + wide.LocalSource()).find("const KernelDef"), std::string::npos);
    EXPECT_NE((wide.MovedSource() + wide.LocalSource())
                  .find(custom ? "kRunFuncImpl, kGraphBound, true}" : "kRunFuncImpl, kGraphBound, false}"),
              std::string::npos);
  }
}

TEST(ProgramCodegenCoverage, PlainKernelEmissionRejectsMalformedPortsAndEnums) {
  codegen_detail::DynamicProgramModel model;
  model.graph_chain_count = 1U;
  model.main.resize(1U);
  model.main[0U].outputs = {1U};
  codegen_detail::SharedPlanData source;
  EXPECT_TRUE(codegen_detail::EmitProgramInitializer(model, source).empty());
  model.main[0U].outputs = {0U};
  model.main[0U].impl_type = static_cast<KernelImplType>(UINT32_MAX);
  EXPECT_TRUE(codegen_detail::EmitProgramInitializer(model, source).empty());
}

TEST(ProgramCodegenCoverage, ColdSharedTablesLeaveInitializerCallbacksInModel) {
  codegen_detail::SharedPlanData shared;
  const auto plain = shared.Declare("uint32_t", "7U,", 1U);
  const auto callback =
      shared.Declare("CustomConstChainDef", "{0U, nullptr, &LocalInitializer, nullptr},", 1U, false, /*local=*/true);
  const auto moved = shared.Declare("NewPlainType", "{9U},", 1U);
  const auto local = shared.Declare("NewPlainType", "{9U},", 1U, false, /*local=*/true);
  EXPECT_NE(moved, local);
  EXPECT_NE(shared.MovedSource().find("NewPlainType"), std::string::npos);
  EXPECT_NE(shared.LocalSource().find("NewPlainType"), std::string::npos);
  EXPECT_NE(plain, callback);
  EXPECT_NE(shared.MovedSource().find("7U,"), std::string::npos);
  EXPECT_EQ(shared.MovedSource().find("LocalInitializer"), std::string::npos);
  EXPECT_NE(shared.LocalSource().find("LocalInitializer"), std::string::npos);
  EXPECT_NE(shared.Declarations().find("extern OM2_PRIVATE const uint32_t"), std::string::npos);
  EXPECT_EQ(shared.Declarations().find("CustomConstChainDef"), std::string::npos);
}

TEST(ProgramCodegenCoverage, SessionIdBindingStoresInlineScalarInsteadOfMemberAddress) {
  ProgramBodyCodegenResult generated;
  ASSERT_EQ(ProgramBodyCodegen().Generate(ConstantProgram(), CoverageOptions(), generated), ge::SUCCESS);
  std::string runtime;
  ASSERT_NO_FATAL_FAILURE(GeneratedArtifactText(generated, "runtime/om2_dyn_runtime.cc", runtime));
  const auto begin = runtime.find("aclError RuntimeImpl::BindLoadSession(");
  ASSERT_NE(begin, std::string::npos);
  const auto binding = runtime.substr(begin, runtime.find("\n}\n", begin) + 2U - begin);
  ASSERT_NE(binding.find("*chains_[chain_index].GetPointer<uint64_t>() = session_id_;"), std::string::npos);
  EXPECT_EQ(binding.find("Set(&session_id_"), std::string::npos);

  auto holder = KernelRunContextFaker().KernelIONum(2U, 0U).Build();
  auto *context = holder.GetContext<KernelContext>();
  uint64_t session_id = 0U;
  for (const auto value : std::array<uint64_t, 4U>{0U, 1U, UINT64_C(0x123456789abcdef0), UINT64_MAX}) {
    session_id = value;
    for (size_t index = 0U; index < 2U; ++index) {
      auto &chain = *context->MutableInput(index);
      EXPECT_FALSE(chain.HasDeleter());
      *chain.GetPointer<uint64_t>() = session_id;
      EXPECT_EQ(*chain.GetPointer<uint64_t>(), value);
      EXPECT_EQ(*context->GetInputPointer<uint64_t>(index), value);
      EXPECT_NE(*context->GetInputPointer<uint64_t>(index), reinterpret_cast<uintptr_t>(&session_id));
      EXPECT_FALSE(chain.HasDeleter());
    }
    session_id = ~value;
    EXPECT_EQ(*context->GetInputPointer<uint64_t>(0U), value);
  }
}

}  // namespace
}  // namespace om2
}  // namespace gert
