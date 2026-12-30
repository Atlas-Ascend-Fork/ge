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
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <initializer_list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <sys/utsname.h>
#include <vector>
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "ge/ge_api_v2.h"
#include "ge/ge_ir_build.h"
#include "init_ge.h"
#include "graph/execute/model_executor.h"
#include "graph/manager/graph_var_manager.h"
#include "runtime/om2/om2_model_manager.h"
#include "graph/manager/graph_manager.h"
#include "graph/utils/graph_utils_ex.h"
#include "framework/common/helper/om2_package_helper.h"
#include "common/helper/om2/om2_utils.h"
#include "framework/runtime/om2_model_executor.h"
#include "framework/common/gert_model_data_utils.h"
#include "framework/common/gert_model_data_deserialize.h"
#include "framework/common/gert_model_data_serialize.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/attr_utils.h"
#include "register/core_num_utils.h"
#include "common/util/error_manager/error_manager.h"
#include "ge_running_env/ge_running_env_faker.h"
#include "session/ge_session_impl.h"
#include "../../common/om2_generated_model_runner.h"
#include "graph/utils/op_desc_utils_ex.h"
#include "common/share_graph.h"
#include "faker/ge_model_builder.h"
#include "stub/gert_runtime_stub.h"
#include "../../common/om2_dynamic_host_graph.h"
#include "../../ut/ge/graph/load/om2_package_test_utils.h"

namespace ge {
namespace {
constexpr auto kSourceJson = R"({
      "version":1,"name":"matmul_source","type":"MatMul",
      "inputs":[{"dtype":"DT_FLOAT","origin_format":2,"storage_format":2},
                {"dtype":"DT_FLOAT","origin_format":2,"storage_format":2}],
      "outputs":[{"dtype":"DT_FLOAT","origin_format":2,"storage_format":2},
                 {"dtype":"DT_FLOAT","origin_format":2,"storage_format":2}],
      "ir_inputs":[{"start":0,"count":2}],"ir_outputs":[],
      "attrs":[{"name":"axis","type":"int64","value":-7},{"name":"axes","type":"list<int64>","value":[]}]
    })";

class Om2DynamicOnlineST : public om2_test::DynamicPackageTest {
 protected:
  void SetUp() override {
    DynamicPackageTest::SetUp();
    GetThreadLocalContext().SetGraphOption(
        {{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)},
         {"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
    const std::map<AscendString, AscendString> options{
        {"ge.modelFormat", AscendString(std::to_string(MODEL_FORMAT_OM2).c_str())}};
    ASSERT_EQ(GEInitializeV2(options), SUCCESS);
    session_ = std::make_unique<GeSession>(options);
  }
  void TearDown() override {
    session_.reset();
    EXPECT_EQ(GEFinalizeV2(), SUCCESS);
    DynamicPackageTest::TearDown();
  }
  void ExpectRejectedSourceOptions(std::initializer_list<std::pair<const char *, const char *>> cases,
                                   const bool mode_sentinel = false) {
    GeRunningEnvFaker().InstallDefault();
    uint32_t id = 991U;
    for (const auto &option : cases) {
      SCOPED_TRACE(option.first);
      om2_test::ScopedEnvVar multi("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM",
                                   std::string(option.first) == "ENABLE_DYNAMIC_SHAPE_MULTI_STREAM" ? "1" : "");
      om2_test::ScopedEnvVar memory("GE_USE_STATIC_MEMORY",
                                    std::string(option.first) == "GE_USE_STATIC_MEMORY" ? option.second : "");
      auto graph = gert::ShareGraph::OnlyDataGraph({-1, 2, 3, 4}, {-1, 2, 3, 4});
      std::map<AscendString, AscendString> options{{"ge.modelFormat", "7"}, {option.first, option.second}};
      const auto *error_key = mode_sentinel ? "ge.experiment.dynamicGraphParallelMode" : option.first;
      if (mode_sentinel) {
        options[error_key] = "3";
      }
      ASSERT_EQ(session_->AddGraph(id, graph, options), SUCCESS);
      (void)ErrorManager::GetInstance().GetErrorMessage();
      EXPECT_EQ(session_->impl_->CompileGraph(id, {}), 145000U);
      const auto message = ErrorManager::GetInstance().GetErrorMessage();
      EXPECT_NE(message.find("E10001"), std::string::npos);
      EXPECT_NE(message.find(error_key), std::string::npos);
      if (mode_sentinel) {
        EXPECT_EQ(message.find(option.first), std::string::npos);
      }
      EXPECT_FALSE(session_->impl_->GetBuildFlag(id));
      EXPECT_EQ(session_->RemoveGraph(id++), SUCCESS);
    }
  }
  void AddAffine(const uint32_t id, const bool fail = false) {
    auto graph = gert::om2_test::AffineGraph(false, fail);
    ASSERT_NE(graph, nullptr);
    auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
    ASSERT_NE(facade, nullptr);
    const std::map<AscendString, AscendString> options{
        {"ge.modelFormat", AscendString(std::to_string(MODEL_FORMAT_OM2).c_str())},
        {"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}};
    ASSERT_EQ(session_->AddGraph(id, *facade, options), SUCCESS);
    ASSERT_EQ(session_->CompileGraph(id), SUCCESS);
    ASSERT_EQ(session_->LoadGraph(id, {}, nullptr), SUCCESS);
  }
  enum class SourceOpCase { kOperator, kGNode, kBenchmarkWithoutJson, kBenchmarkWithJson };

  void RunRestoredSource(uint32_t id, const std::string &graph_name, const ModelBufferData &archive) {
    ASSERT_EQ(session_->LoadGraph(id, {}, nullptr), SUCCESS);
    ASSERT_EQ(RunAffine(id, 4, nullptr), SUCCESS);
    const auto path = std::filesystem::path(std::getenv("ASCEND_WORK_PATH")) / graph_name;
    ASSERT_EQ(aclgrphSaveModel(path.c_str(), archive), SUCCESS);
    ASSERT_EQ(session_->RemoveGraph(id), SUCCESS);
    ModelData loaded;
    ASSERT_EQ(gert::LoadOm2DataFromFile(path.string() + ".om2", loaded), SUCCESS);
    const std::unique_ptr<const uint8_t[]> owned(static_cast<const uint8_t *>(loaded.model_data));
    gert::GertModelData restored;
    ASSERT_EQ(gert::DeserializeGertModelData(owned.get(), loaded.model_len, &restored), SUCCESS);
    ASSERT_FALSE(restored.models.empty());
    om2_test::GeneratedModelRunner runner;
    ASSERT_TRUE(runner.Open(*restored.models[0]->runtime)) << runner.Error();
    GertModelLoadConfig load;
    ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
    std::array<float, 2U> input_values{{3.0F, 4.0F}}, coefficients{{2.0F, -3.0F}}, result{};
    gert::Tensor input_tensor({{2}, {2}}, {FORMAT_ND, FORMAT_ND, {}}, gert::kOnHost, DT_FLOAT, input_values.data());
    gert::Tensor params_tensor({{2}, {2}}, {FORMAT_ND, FORMAT_ND, {}}, gert::kOnHost, DT_FLOAT, coefficients.data());
    gert::Tensor output_tensor({{2}, {2}}, {FORMAT_ND, FORMAT_ND, {}}, gert::kOnHost, DT_FLOAT, result.data());
    gert::Tensor *inputs[] = {&input_tensor, &params_tensor};
    gert::Tensor *outputs[] = {&output_tensor};
    GertModelRunConfig run;
    run.input_count = 2U;
    run.input_data = inputs;
    run.output_count = 1U;
    run.output_data = outputs;
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_FLOAT_EQ(result[0], 3.0F);
    EXPECT_FLOAT_EQ(result[1], 5.0F);
    EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
  }

  void ConnectSourceGraph(Graph &graph, Operator &input, Operator &parameters, Operator &output, Operator &kernel,
                          bool import_operators) {
    if (import_operators) {
      kernel.SetInput(0U, input, 0U).SetInput(1U, parameters, 0U).SetInput(2U, output, 0U);
      graph.SetInputs({input, parameters});
    } else {
      auto input_node = graph.AddNodeByOp(input);
      auto parameters_node = graph.AddNodeByOp(parameters);
      auto output_node = graph.AddNodeByOp(output);
      auto kernel_node = graph.AddNodeByOp(kernel);
      ASSERT_EQ(graph.AddDataEdge(input_node, 0, kernel_node, 0), GRAPH_SUCCESS);
      ASSERT_EQ(graph.AddDataEdge(parameters_node, 0, kernel_node, 1), GRAPH_SUCCESS);
      ASSERT_EQ(graph.AddDataEdge(output_node, 0, kernel_node, 2), GRAPH_SUCCESS);
    }
  }

  void CompileSourceGraph(uint32_t id, Graph &graph, GNode &kernel_node, AscendString &source_json,
                          bool import_operators, ModelBufferData &archive) {
    const std::map<AscendString, AscendString> options{
        {"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}};
    ASSERT_EQ(session_->AddGraph(id, graph, options), SUCCESS);
    if (import_operators) {
      EXPECT_NE(session_->CompileGraph(id), SUCCESS);
      ASSERT_EQ(kernel_node.SetAttr(AscendString(gert::attr::kSourceOp), source_json), GRAPH_SUCCESS);
    }
    const auto start = std::chrono::steady_clock::now();
    ASSERT_EQ(session_->CompileGraph(id), SUCCESS);
    const auto elapsed =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    GraphNodePtr compiled;
    ASSERT_EQ(session_->impl_->GetInnerSession()->getGraphManagerObj().GetGraphNode(id, compiled), SUCCESS);
    const auto data = compiled->GetGeRootModel()->GetOm2ModelData();
    ASSERT_NE(data, nullptr);
    ASSERT_EQ(gert::SerializeGertModelData(*data, archive, false), SUCCESS);
    RecordProperty("compile_ms", static_cast<int>(elapsed.count()));
    RecordProperty("om2_bytes", static_cast<int>(archive.length));
  }

  void CheckSourceOpFromPublicGraph(SourceOpCase test_case) {
    const bool import_operators = test_case == SourceOpCase::kGNode;
    const bool compile_only =
        test_case == SourceOpCase::kBenchmarkWithoutJson || test_case == SourceOpCase::kBenchmarkWithJson;
    constexpr uint32_t id = 705U;

    const auto fixture = gert::om2_test::AffineGraph(false);
    ASSERT_NE(fixture, nullptr);
    const auto op = [&fixture](const char *name) {
      auto *node = ExecuteGraphUtils::FindNodeFromAllNodes(fixture.get(), name);
      return OpDescUtils::CreateOperatorFromOpDesc(node->GetOpDescPtr());
    };
    auto input = op("input");
    auto parameters = op("parameters");
    auto output = op("output");
    auto *affine = ExecuteGraphUtils::FindNodeFromAllNodes(fixture.get(), "affine");
    auto affine_desc = affine->GetOpDescPtr();
    if (test_case != SourceOpCase::kBenchmarkWithoutJson) {
      OpDescUtilsEx::SetType(affine_desc, "Om2ExternalGeneratorSourceAffine");
    }
    auto kernel = op("affine");

    Graph graph(import_operators ? "source_op_import" : "source_op_add", static_cast<GraphKind>(1));
    ASSERT_NO_FATAL_FAILURE(ConnectSourceGraph(graph, input, parameters, output, kernel, import_operators));
    const auto output_node = graph.FindNodeByName(AscendString("output"));
    const auto kernel_node = graph.FindNodeByName(AscendString("affine"));
    ASSERT_NE(output_node, nullptr);
    ASSERT_NE(kernel_node, nullptr);
    ASSERT_EQ(graph.SetOutputs(std::vector<std::pair<GNode, int32_t>>{{*output_node, 0}}), GRAPH_SUCCESS);
    const auto execute = GraphUtilsEx::Graph2ExecuteGraph(graph);
    ASSERT_NE(execute, nullptr);
    for (const auto &attribute : AttrUtils::GetAllAttrs(fixture.get())) {
      ASSERT_EQ(execute->SetAttr(attribute.first, attribute.second), GRAPH_SUCCESS);
    }
    // Both public entry points write after graph construction and edge attachment.
    AscendString source_json(kSourceJson);
    if (import_operators) {
      AscendString invalid("{}");
      ASSERT_EQ(kernel_node->SetAttr(AscendString(gert::attr::kSourceOp), invalid), GRAPH_SUCCESS);
    } else if (test_case != SourceOpCase::kBenchmarkWithoutJson) {
      kernel.SetAttr(gert::attr::kSourceOp, source_json);
    }

    ModelBufferData archive;
    ASSERT_NO_FATAL_FAILURE(CompileSourceGraph(id, graph, *kernel_node, source_json, import_operators, archive));
    if (compile_only) {
      ASSERT_EQ(session_->RemoveGraph(id), SUCCESS);
      return;
    }

    ASSERT_NO_FATAL_FAILURE(RunRestoredSource(id, execute->GetName(), archive));
  }

  Status RunAffine(const uint32_t id, const int64_t count, void *stream, const float scale = 2.0F) {
    std::vector<float> input(count, 3.0F), output(count, -77.0F);
    std::array<float, 2> coefficients{scale, -3.0F};
    std::vector<gert::Tensor> inputs;
    inputs.emplace_back(gert::StorageShape({count}, {count}), gert::StorageFormat(FORMAT_ND, FORMAT_ND, {}),
                        gert::kOnHost, DT_FLOAT, input.data());
    inputs.emplace_back(gert::StorageShape({2}, {2}), gert::StorageFormat(FORMAT_ND, FORMAT_ND, {}), gert::kOnHost,
                        DT_FLOAT, coefficients.data());
    std::vector<gert::Tensor> outputs;
    outputs.emplace_back(gert::StorageShape({count}, {count}), gert::StorageFormat(FORMAT_ND, FORMAT_ND, {}),
                         gert::kOnHost, DT_FLOAT, output.data());
    outputs[0].SetSize(output.size() * sizeof(float));
    const auto ret = stream == nullptr ? session_->RunGraph(id, inputs, outputs)
                                       : session_->RunGraphWithStreamAsync(id, stream, inputs, outputs);
    if (ret == SUCCESS) {
      if (stream != nullptr) {
        EXPECT_EQ(aclrtSynchronizeStream(stream), ACL_SUCCESS);
      }
      if (outputs.size() != 1U) {
        ADD_FAILURE() << "unexpected output count";
        return FAILED;
      }
      EXPECT_EQ(outputs[0].GetStorageShape(), gert::Shape({count}));
      EXPECT_EQ(outputs[0].GetDataType(), DT_FLOAT);
      EXPECT_EQ(outputs[0].GetPlacement(), gert::kOnHost);
      EXPECT_EQ(outputs[0].GetSize(), input.size() * sizeof(float));
      const auto *actual = outputs[0].GetData<float>();
      if (actual == nullptr || outputs[0].GetSize() < input.size() * sizeof(float)) {
        ADD_FAILURE() << "missing output storage";
        return FAILED;
      }
      for (int64_t i = 0; i < count; ++i) {
        EXPECT_FLOAT_EQ(actual[i], 3.0F * scale - 3.0F);
      }
      if (stream != nullptr) {
        EXPECT_EQ(actual, output.data());
      }
    }
    return ret;
  }
  gert::GertRuntimeStub stub_;
  std::unique_ptr<GeSession> session_;
};

TEST_F(Om2DynamicOnlineST, SourceOpWrittenThroughOperatorAfterAddNodeByOp) {
  // slow_test_limit = 3000
  CheckSourceOpFromPublicGraph(SourceOpCase::kOperator);
}

TEST_F(Om2DynamicOnlineST, SourceOpWrittenThroughGNodeAfterSetInputs) {
  // slow_test_limit = 3000
  CheckSourceOpFromPublicGraph(SourceOpCase::kGNode);
}

TEST_F(Om2DynamicOnlineST, SourceOpRequiredNodesCannotShareAnExternalIndex) {
  constexpr uint32_t id = 706U;
  auto graph = gert::om2_test::AffineGraph(false);
  ASSERT_NE(graph, nullptr);
  auto *first = ExecuteGraphUtils::FindNodeFromAllNodes(graph.get(), "affine");
  ASSERT_NE(first, nullptr);
  auto desc = first->GetOpDescPtr();
  OpDescUtilsEx::SetType(desc, "Om2ExternalGeneratorSourceAffine");
  auto *missing = gert::om2_test::AddNode(*graph, "missing_source", "Om2ExternalGeneratorSourceAffine",
                                          {desc->GetInputDesc(0), desc->GetInputDesc(1), desc->GetInputDesc(2)}, {});
  ASSERT_NE(missing, nullptr);
  for (int32_t port = 0; port < 3; ++port) {
    auto *edge = first->GetInDataEdgeByIndex(port);
    ASSERT_NE(edge, nullptr);
    ASSERT_NE(graph->AddEdge(edge->src, edge->src_output, missing, port), nullptr);
  }
  ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kSourceOp, R"({
    "version":1,"name":"only_first","type":"MatMul","inputs":[],"outputs":[],
    "ir_inputs":[],"ir_outputs":[],"attrs":[]
  })"));
  ASSERT_TRUE(AttrUtils::SetInt(missing->GetOpDescBarePtr(), gert::kComputeNodeIndex, 0));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  ASSERT_EQ(session_->AddGraph(id, *facade), SUCCESS);
  stub_.GetSlogStub().Clear();
  EXPECT_NE(session_->CompileGraph(id), SUCCESS);
  EXPECT_NE(stub_.GetSlogStub().FindLog(
                DLOG_ERROR,
                "OM2 kernel missing_source type Om2ExternalGeneratorSourceAffine requires CNI: missing gert.source_op"),
            -1);
}

TEST_F(Om2DynamicOnlineST, SourceOpOptionalNodeStillRejectsInvalidJson) {
  constexpr uint32_t id = 707U;
  auto graph = gert::om2_test::AffineGraph(false);
  ASSERT_NE(graph, nullptr);
  auto *affine = ExecuteGraphUtils::FindNodeFromAllNodes(graph.get(), "affine");
  ASSERT_NE(affine, nullptr);
  ASSERT_TRUE(AttrUtils::SetStr(affine->GetOpDescBarePtr(), gert::attr::kSourceOp, R"({
    "version":1,"name":"optional","type":"MatMul","inputs":[],"outputs":[],
    "ir_inputs":[],"ir_outputs":[],"attrs":[{"name":"x","type":"list<tensor>","value":[]}]
  })"));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  ASSERT_EQ(session_->AddGraph(id, *facade), SUCCESS);
  stub_.GetSlogStub().Clear();
  EXPECT_NE(session_->CompileGraph(id), SUCCESS);
  EXPECT_NE(stub_.GetSlogStub().FindLog(DLOG_ERROR, "gert.source_op affine $.attrs[0].type"), -1);
}

TEST_F(Om2DynamicOnlineST, SourceOpBenchmarkWithoutJson) {
  // slow_test_limit = 3000
  CheckSourceOpFromPublicGraph(SourceOpCase::kBenchmarkWithoutJson);
}

TEST_F(Om2DynamicOnlineST, SourceOpBenchmarkWithJson) {
  // slow_test_limit = 3000
  CheckSourceOpFromPublicGraph(SourceOpCase::kBenchmarkWithJson);
}

/**
 * 用例描述：动态在线模型独立卸载、运行失败恢复和图 ID 复用。
 * 预置条件：真实生成普通及可控失败的 Host 模型，仅 RTS 和运算 Kernel 为测试桩。
 * 测试步骤：同一 Session 加载两个模型并交替同步运行；移除第一个后继续运行第二个；
 *           第二个模型正常执行、失败、恢复后移除；复用第一个图 ID，以 stream 执行变化 shape。
 * 预期结果：每轮数值、shape、placement 正确；卸载不影响其他模型；失败不残留运行中标记；
 *           ID 可复用，异步执行使用用户输出内存，所有模型均可删除。
 */
TEST_F(Om2DynamicOnlineST, ExecuteGraphsPreservePeersRecoverFromFailureAndReuseId) {
  // slow_test_limit = 7500
  // Three real compilations cover peer isolation, failure recovery and ID reuse.
  ASSERT_NO_FATAL_FAILURE(AddAffine(701U));
  ASSERT_NO_FATAL_FAILURE(AddAffine(703U, true));
  ASSERT_EQ(RunAffine(701U, 2, nullptr), SUCCESS);
  ASSERT_EQ(RunAffine(703U, 4, nullptr), SUCCESS);
  ASSERT_EQ(RunAffine(701U, 3, nullptr), SUCCESS);
  ASSERT_EQ(RunAffine(701U, 5, nullptr), SUCCESS);
  ASSERT_EQ(session_->RemoveGraph(701U), SUCCESS);
  ASSERT_EQ(RunAffine(703U, 6, nullptr), SUCCESS);
  ASSERT_EQ(RunAffine(703U, 3, nullptr), SUCCESS);
  EXPECT_NE(RunAffine(703U, 3, nullptr, -9999.0F), SUCCESS);
  ASSERT_EQ(RunAffine(703U, 5, nullptr), SUCCESS);
  ASSERT_EQ(session_->RemoveGraph(703U), SUCCESS);

  // Session forbids mixing synchronous and asynchronous APIs on one loaded graph.
  ASSERT_NO_FATAL_FAILURE(AddAffine(701U));
  aclrtStream stream = nullptr;
  ASSERT_EQ(aclrtCreateStream(&stream), ACL_SUCCESS);
  const auto first_ret = RunAffine(701U, 3, stream);
  const auto second_ret = RunAffine(701U, 5, stream);
  EXPECT_EQ(aclrtDestroyStream(stream), ACL_SUCCESS);
  ASSERT_EQ(first_ret, SUCCESS);
  ASSERT_EQ(second_ret, SUCCESS);
  ASSERT_EQ(session_->RemoveGraph(701U), SUCCESS);
}
void BuildGatherRoot(GeRootModelPtr &root) {
  auto graph = gert::ShareGraph::BuildGatherShapesGraph();
  ASSERT_NE(graph, nullptr);
  // Shape-only graph: this case checks online execution without a weight dependency.
  auto second_desc = graph->FindNode("const1")->GetOpDesc();
  OpDescUtilsEx::SetType(second_desc, DATA);
  ASSERT_TRUE(AttrUtils::SetInt(second_desc, "index", 1));
  const GeTensorDesc second_input_desc(GeShape({-1, -1}), FORMAT_ND, DT_INT64);
  ASSERT_EQ(second_desc->UpdateOutputDesc(0U, second_input_desc), GRAPH_SUCCESS);
  ASSERT_EQ(second_desc->AddInputDesc("x", second_input_desc), GRAPH_SUCCESS);
  graph->SetInputSize(2U);
  ASSERT_NE(graph->AddInputNode(graph->FindNode("const1")), nullptr);
  auto gather_desc = graph->FindNode("gathershapes")->GetOpDesc();
  // The shared GraphConverter fixture predates IR recovery and declares x as
  // Required. Full ModelConverter needs the current registered Dynamic input.
  OpDescUtilsEx::SetType(gather_desc, "GatherShapes");
  auto &input_names = gather_desc->MutableAllInputName();
  input_names.clear();
  input_names["x0"] = 0U;
  input_names["x1"] = 1U;
  ASSERT_EQ(gather_desc->UpdateInputDesc(1U, second_input_desc), GRAPH_SUCCESS);
  const GeTensorDesc output_desc(GeShape({2}), FORMAT_ND, DT_INT64);
  ASSERT_EQ(gather_desc->UpdateOutputDesc(0U, output_desc), GRAPH_SUCCESS);
  ASSERT_EQ(graph->FindNode("NetOutput")->GetOpDescBarePtr()->UpdateInputDesc(0U, output_desc), GRAPH_SUCCESS);
  ASSERT_EQ(graph->TopologicalSorting(), GRAPH_SUCCESS);

  root = gert::GeModelBuilder(graph).BuildGeRootModel();
  ASSERT_NE(root, nullptr);
}

void CheckGatherOutput(const std::vector<gert::Tensor> &outputs, const int64_t dimension) {
  ASSERT_EQ(outputs.size(), 1U);
  EXPECT_EQ(outputs[0].GetDataType(), DT_INT64);
  EXPECT_EQ(outputs[0].GetStorageShape(), gert::Shape({2}));
  ASSERT_NE(outputs[0].GetData<int64_t>(), nullptr);
  ASSERT_GE(outputs[0].GetSize(), 2U * sizeof(int64_t));
  EXPECT_EQ(outputs[0].GetData<int64_t>()[0], dimension + 1);
  EXPECT_EQ(outputs[0].GetData<int64_t>()[1], dimension);
}

constexpr std::array<int64_t, 2U> kGatherDimensions{3, 7};
using GatherInputSlots = std::array<std::vector<gert::Tensor>, kGatherDimensions.size()>;

std::vector<gert::Tensor> GatherInputs(const int64_t dimension) {
  std::vector<gert::Tensor> inputs;
  inputs.emplace_back(gert::StorageShape({1, 2, dimension, 4}, {1, 2, dimension, 4}),
                      gert::StorageFormat(FORMAT_ND, FORMAT_ND, {}), gert::kOnHost, DT_FLOAT, nullptr);
  inputs.emplace_back(gert::StorageShape({dimension + 1, 6}, {dimension + 1, 6}),
                      gert::StorageFormat(FORMAT_ND, FORMAT_ND, {}), gert::kOnHost, DT_INT64, nullptr);
  return inputs;
}

std::vector<gert::Tensor> GatherOutputs(std::array<int64_t, 2U> &buffer) {
  gert::Tensor output({{2}, {2}}, {FORMAT_ND, FORMAT_ND, {}}, gert::kOnHost, DT_INT64, buffer.data());
  output.SetSize(sizeof(buffer));
  std::vector<gert::Tensor> outputs;
  outputs.emplace_back(std::move(output));
  return outputs;
}

void LoadGatherModel(ModelExecutor &executor, const GeRootModelPtr &root, const GraphId graph_id, const bool om2,
                     GraphNodePtr &node) {
  const std::map<std::string, std::string> options{
      {"ge.modelFormat", std::to_string(om2 ? MODEL_FORMAT_OM2 : MODEL_FORMAT_OM)},
      {"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}};
  GetThreadLocalContext().SetGraphOption(options);
  if (om2 && root->GetOm2ModelData() == nullptr) {
    auto generated = std::make_shared<gert::GertModelData>();
    ASSERT_EQ(Om2PackageHelper().BuildDynamicGertModelData(root, *generated), SUCCESS);
    root->SetOm2ModelData(generated);
  }
  node = std::make_shared<GraphNode>(graph_id);
  node->SetGeRootModel(root);
  node->SetOptions(options);
  node->SetAsync(true);
  ASSERT_EQ(executor.LoadGraph(root, node), SUCCESS);
  if (om2) {
    const auto loaded = Om2ModelManager::GetInstance().GetModelExecutor(root->GetModelId());
    ASSERT_NE(loaded, nullptr);
    ASSERT_TRUE(loaded->IsDynamicModel());
  }
}

void RunGatherCallback(ModelExecutor &executor, const GraphNodePtr &node, const uint64_t session_id,
                       const int64_t dimension) {
  const auto graph_id = node->GetGraphId();
  using RunResult = std::pair<Status, std::vector<gert::Tensor>>;
  auto completion = std::make_shared<std::promise<RunResult>>();
  auto future = completion->get_future();
  auto args = std::make_shared<RunArgs>();
  args->graph_node = node;
  args->graph_id = graph_id;
  args->session_id = session_id;
  args->context = GetThreadLocalContext();
  args->error_context = error_message::ErrorManagerContext{};
  args->input_tensor = GatherInputs(dimension);
  args->callback = [completion](Status status, std::vector<gert::Tensor> &tensors) {
    completion->set_value({status, std::move(tensors)});
  };
  node->Lock();
  const auto push_status = executor.PushRunArgs(args);
  if (push_status != SUCCESS) {
    node->Unlock();
  }
  ASSERT_EQ(push_status, SUCCESS);
  ASSERT_EQ(future.wait_for(std::chrono::seconds(5)), std::future_status::ready);
  const auto result = future.get();
  ASSERT_EQ(result.first, SUCCESS);
  ASSERT_NO_FATAL_FAILURE(CheckGatherOutput(result.second, dimension));
}

class DeterministicGatherAcl final : public gert::AclRuntimeStubImpl {
 public:
  void EnableRendezvous(bool enabled) {
    rendezvous_ = enabled;
  }

  aclError aclrtSetSysParamOpt(aclSysParamOpt option, int64_t value) override {
    const auto result = AclRuntimeStubImpl::aclrtSetSysParamOpt(option, value);
    if (result != ACL_SUCCESS || option != ACL_OPT_DETERMINISTIC || !rendezvous_) {
      return result;
    }
    // The base stub has released its record lock before we wait for the other Run.
    std::unique_lock<std::mutex> lock(rendezvous_mutex_);
    if (++arrivals_ == 2U) {
      rendezvous_cv_.notify_all();
    }
    return rendezvous_cv_.wait_for(lock, std::chrono::seconds(5), [this] { return arrivals_ >= 2U; })
               ? ACL_SUCCESS
               : ACL_ERROR_FAILURE;
  }

  aclError aclrtSetCurrentContext(aclrtContext context) override {
    current_context_ = context;
    return ACL_SUCCESS;
  }

  aclError aclrtGetCurrentContext(aclrtContext *context) override {
    if (current_context_ == nullptr) {
      return AclRuntimeStubImpl::aclrtGetCurrentContext(context);
    }
    *context = current_context_;
    return ACL_SUCCESS;
  }

  aclError aclrtCtxSetSysParamOpt(aclSysParamOpt option, int64_t value) override {
    const auto result = AclRuntimeStubImpl::aclrtCtxSetSysParamOpt(option, value);
    if (result == ACL_SUCCESS && option == ACL_OPT_DETERMINISTIC) {
      const std::lock_guard<std::mutex> lock(context_mutex_);
      context_levels_[current_context_] = value;
    }
    return result;
  }

  aclError aclrtCtxGetSysParamOpt(aclSysParamOpt option, int64_t *value) override {
    if (option != ACL_OPT_DETERMINISTIC || value == nullptr) {
      return AclRuntimeStubImpl::aclrtCtxGetSysParamOpt(option, value);
    }
    *value = ContextLevel(current_context_);
    return ACL_SUCCESS;
  }

  int64_t ContextLevel(aclrtContext context) {
    const std::lock_guard<std::mutex> lock(context_mutex_);
    const auto it = context_levels_.find(context);
    return it == context_levels_.end() ? 0 : it->second;
  }

  aclError aclrtGetSysParamOpt(aclSysParamOpt option, int64_t *value) override {
    if (option != ACL_OPT_DETERMINISTIC || value == nullptr) {
      return AclRuntimeStubImpl::aclrtGetSysParamOpt(option, value);
    }
    const auto records = GetSysParamSetRecords();
    const auto it = std::find_if(records.rbegin(), records.rend(),
                                 [option](const auto &record) { return record.opt == option && !record.is_context; });
    *value = it == records.rend() ? 0 : it->value;
    return ACL_SUCCESS;
  }

 private:
  static thread_local aclrtContext current_context_;
  std::mutex context_mutex_;
  std::map<aclrtContext, int64_t> context_levels_;
  bool rendezvous_ = false;
  std::mutex rendezvous_mutex_;
  std::condition_variable rendezvous_cv_;
  size_t arrivals_ = 0U;
};

thread_local aclrtContext DeterministicGatherAcl::current_context_ = nullptr;

struct ScopedGatherAcl {
  explicit ScopedGatherAcl(AclRuntimeStub &acl, bool use_for_callbacks = false)
      : saved(AclRuntimeStub::GetInstance()),
        original_instance(AclRuntimeStub::instance_),
        use_for_callbacks(use_for_callbacks) {
    if (use_for_callbacks) {
      AclRuntimeStub::SetInstance(std::shared_ptr<AclRuntimeStub>(original_instance, &acl));
    }
    AclRuntimeStub::Install(&acl);
  }

  ~ScopedGatherAcl() {
    AclRuntimeStub::Install(saved);
    if (use_for_callbacks) {
      AclRuntimeStub::SetInstance(original_instance);
    }
  }

  AclRuntimeStub *saved;
  std::shared_ptr<AclRuntimeStub> original_instance;
  bool use_for_callbacks;
};

struct DeterministicGatherResources {
  explicit DeterministicGatherResources(const uint64_t session) : session_id(session) {}

  ~DeterministicGatherResources() {
    (void)executor.Finalize();
    for (const auto stream : streams) {
      if (stream != nullptr) {
        (void)aclrtDestroyStream(stream);
      }
    }
    for (const auto context : contexts) {
      if (context != nullptr) {
        (void)aclrtDestroyContext(context);
      }
    }
    VarManagerPool::Instance().RemoveVarManager(session_id);
  }

  ModelExecutor executor;
  const uint64_t session_id;
  std::array<aclrtStream, 2U> streams{};
  std::array<aclrtContext, 2U> contexts{};
};

void CheckDeterministicReads(const int64_t expected) {
  int64_t system = -1;
  int64_t context = -1;
  ASSERT_EQ(aclrtGetSysParamOpt(ACL_OPT_DETERMINISTIC, &system), ACL_SUCCESS);
  ASSERT_EQ(aclrtCtxGetSysParamOpt(ACL_OPT_DETERMINISTIC, &context), ACL_SUCCESS);
  EXPECT_EQ(system, expected);
  EXPECT_EQ(context, expected);
}

struct GatherRunConfig {
  uint32_t cube;
  uint32_t vector;
  int64_t level;
};

void RunGatherSerial(DeterministicGatherAcl &acl, DeterministicGatherResources &resources, const GraphNodePtr &node,
                     const GatherRunConfig &config, std::vector<int64_t> &writes,
                     const GatherInputSlots &inputs_by_shape) {
  const auto graph_id = node->GetGraphId();
  const auto stream = resources.streams[0];
  const auto check_writes = [&] {
    if (config.level >= 0) {
      writes.push_back(config.level);
    }
    ASSERT_NO_FATAL_FAILURE(gert::om2_test::CheckDeterministicWrites(acl, writes));
    ASSERT_NO_FATAL_FAILURE(CheckDeterministicReads(writes.back()));
  };
  for (size_t i = 0U; i < inputs_by_shape.size(); ++i) {
    const auto dimension = kGatherDimensions[i];
    const auto &inputs = inputs_by_shape[i];
    acl.Clear();
    std::vector<gert::Tensor> sync_outputs;
    node->SetRunFlag(true);
    ASSERT_EQ(resources.executor.RunGraph(node, graph_id, inputs, sync_outputs), SUCCESS);
    EXPECT_FALSE(node->GetRunFlag());
    ASSERT_NO_FATAL_FAILURE(CheckGatherOutput(sync_outputs, dimension));
    ASSERT_NO_FATAL_FAILURE(gert::om2_test::CheckEntryCoreLimits(acl, nullptr, config.cube, config.vector));
    ASSERT_NO_FATAL_FAILURE(check_writes());

    acl.Clear();
    std::array<int64_t, 2U> buffer{};
    auto outputs = GatherOutputs(buffer);
    ASSERT_EQ(resources.executor.ExecuteGraphWithStream(node, graph_id, stream, inputs, outputs), SUCCESS);
    ASSERT_EQ(aclrtSynchronizeStream(stream), ACL_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(CheckGatherOutput(outputs, dimension));
    ASSERT_NO_FATAL_FAILURE(gert::om2_test::CheckEntryCoreLimits(acl, stream, config.cube, config.vector));
    ASSERT_NO_FATAL_FAILURE(check_writes());

    acl.Clear();
    ASSERT_NO_FATAL_FAILURE(RunGatherCallback(resources.executor, node, resources.session_id, dimension));
    ASSERT_NO_FATAL_FAILURE(gert::om2_test::CheckEntryCoreLimits(acl, nullptr, config.cube, config.vector));
    ASSERT_NO_FATAL_FAILURE(check_writes());
  }
}

void RunGatherConcurrently(DeterministicGatherAcl &acl, const GeRootModelPtr &first_root,
                           const GeRootModelPtr &second_root, const std::array<aclrtStream, 2U> &streams,
                           const std::array<aclrtContext, 2U> &contexts) {
  const auto first = Om2ModelManager::GetInstance().GetModelExecutor(first_root->GetModelId());
  const auto second = Om2ModelManager::GetInstance().GetModelExecutor(second_root->GetModelId());
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  ASSERT_NE(first, second);
  ASSERT_NE(first_root->GetModelId(), second_root->GetModelId());
  ASSERT_NE(streams[0], streams[1]);
  ASSERT_NE(contexts[0], contexts[1]);
  const auto prior_writes = acl.GetSysParamSetRecords().size();
  const auto run = [&](const auto &loaded, size_t index, int64_t dimension) {
    ScopedGatherAcl thread_install(acl);
    ASSERT_EQ(aclrtSetCurrentContext(contexts[index]), ACL_SUCCESS);
    std::array<int64_t, 2U> buffer{};
    auto outputs = GatherOutputs(buffer);
    ASSERT_EQ(loaded->RunDynamicOnline(streams[index], GatherInputs(dimension), outputs, nullptr), SUCCESS);
    ASSERT_EQ(aclrtSynchronizeStream(streams[index]), ACL_SUCCESS);
    ASSERT_NO_FATAL_FAILURE(CheckGatherOutput(outputs, dimension));
    ASSERT_NO_FATAL_FAILURE(CheckDeterministicReads(2));
  };
  acl.EnableRendezvous(true);
  auto first_run = std::async(std::launch::async, run, first, 0U, 3);
  auto second_run = std::async(std::launch::async, run, second, 1U, 7);
  first_run.get();
  second_run.get();
  acl.EnableRendezvous(false);
  EXPECT_EQ(acl.ContextLevel(contexts[0]), 2);
  EXPECT_EQ(acl.ContextLevel(contexts[1]), 2);

  const auto writes = acl.GetSysParamSetRecords();
  ASSERT_EQ(writes.size(), prior_writes + 4U);
  size_t context_writes = 0U;
  for (size_t i = prior_writes; i < writes.size(); ++i) {
    EXPECT_EQ(writes[i].opt, ACL_OPT_DETERMINISTIC);
    EXPECT_EQ(writes[i].value, 2);
    context_writes += writes[i].is_context ? 1U : 0U;
  }
  EXPECT_EQ(context_writes, 2U);
}

std::set<std::string> GatherTaskIds() {
  std::set<std::string> result;
  for (const auto &entry : std::filesystem::directory_iterator("/proc/self/task")) {
    result.insert(entry.path().filename().string());
  }
  return result;
}

void RunSharedGatherModel(DeterministicGatherAcl &acl, const GeRootModelPtr &root) {
  DeterministicGatherResources secondary(90288U);
  ASSERT_EQ(VarManager::Instance(secondary.session_id)->Init(0U, secondary.session_id, 0U, 0U), SUCCESS);
  ASSERT_EQ(secondary.executor.Initialize({}, secondary.session_id), SUCCESS);
  GeRootModelPtr second_root;
  ASSERT_NO_FATAL_FAILURE(BuildGatherRoot(second_root));
  ASSERT_NE(root->GetOm2ModelData(), nullptr);
  second_root->SetOm2ModelData(root->GetOm2ModelData());
  GraphNodePtr second_node;
  const auto writes_before_load = acl.GetSysParamSetRecords().size();
  const auto tasks_before = GatherTaskIds();
  {
    // Reuse the same compiled artifact while selecting a different instance schedule at Load.
    om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", "3");
    om2_test::ScopedEnvVar multistream("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
    ASSERT_NO_FATAL_FAILURE(LoadGatherModel(secondary.executor, second_root, 1940U, true, second_node));
  }
  EXPECT_EQ(second_root->GetOm2ModelData().get(), root->GetOm2ModelData().get());
  const auto tasks_after = GatherTaskIds();
  std::vector<std::string> workers;
  std::set_difference(tasks_after.begin(), tasks_after.end(), tasks_before.begin(), tasks_before.end(),
                      std::back_inserter(workers));
  ASSERT_EQ(workers.size(), 3U);
  EXPECT_EQ(acl.GetSysParamSetRecords().size(), writes_before_load);

  ASSERT_EQ(aclrtCreateContext(&secondary.contexts[0], 0), ACL_SUCCESS);
  ASSERT_EQ(aclrtCreateContext(&secondary.contexts[1], 0), ACL_SUCCESS);
  ASSERT_EQ(aclrtCreateStream(&secondary.streams[0]), ACL_SUCCESS);
  ASSERT_EQ(aclrtCreateStream(&secondary.streams[1]), ACL_SUCCESS);
  ASSERT_NO_FATAL_FAILURE(RunGatherConcurrently(acl, root, second_root, secondary.streams, secondary.contexts));
  for (const auto &worker : workers) {
    EXPECT_TRUE(std::filesystem::exists("/proc/self/task/" + worker));
  }
  ASSERT_EQ(secondary.executor.UnloadGraph(second_root, second_node->GetGraphId()), SUCCESS);
  for (const auto &worker : workers) {
    EXPECT_FALSE(std::filesystem::exists("/proc/self/task/" + worker));
  }
}

void ConfigureGatherRoot(const GeRootModelPtr &root, const GatherRunConfig &config) {
  const auto &graph = root->GetRootGraph();
  if (config.cube > 0U) {
    ASSERT_TRUE(AttrUtils::SetBool(graph, "need_set_stream_core_limits", true));
    ASSERT_TRUE(AttrUtils::SetStr(graph, AICORE_NUM, std::to_string(config.cube)));
    ASSERT_TRUE(AttrUtils::SetStr(graph, kVectorCoreNum, std::to_string(config.vector)));
  }
  if (config.level >= 0) {
    ASSERT_TRUE(AttrUtils::SetInt(graph, DETERMINISTIC_LEVEL, config.level));
  }
}

/**
 * 用例描述：对照 RT2 和动态 OM2 的在线控核、确定性配置与输出。
 * 预置条件：GatherShapes 真实 lowering、打包与执行，流和确定性 API 使用记录桩。
 * 测试步骤：连续执行控核与 L2、未配置、显式 L0 的模型。两个独立 OM2 实例复用 L2 产物，以串行/3 worker 选档并发执行。
 * 预期结果：空输出可填充，两个 shape 和 run flag 正确。流核数逐轮配对，未配置保留 L2，L0 清零。
 *           并发实例各自在独立流与 Context 上成功，均读取 L2。
 */
TEST_F(Om2DynamicOnlineST, GeGeneratedModelRunsThroughDynamicOnlineExecutor) {
  // slow_test_limit = 20000
  om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "1");
  om2_test::ScopedEnvVar enable_rt2("ENABLE_RUNTIME_V2", "1");
  DeterministicGatherAcl acl;
  ScopedGatherAcl install(acl, /*use_for_callbacks=*/true);
  DeterministicGatherResources resources(90287U);
  ASSERT_EQ(VarManager::Instance(resources.session_id)->Init(0U, resources.session_id, 0U, 0U), SUCCESS);
  ASSERT_EQ(resources.executor.Initialize({}, resources.session_id), SUCCESS);
  resources.executor.StartRunThread();
  ASSERT_EQ(aclrtCreateStream(&resources.streams[0]), ACL_SUCCESS);
  GraphId graph_id = 1930U;
  for (const bool om2 : {false, true}) {
    std::vector<int64_t> writes;
    acl.ClearDeterministicConfigStub();
    for (const GatherRunConfig config : {GatherRunConfig{2U, 4U, 2}, {0U, 0U, -1}, {0U, 0U, 0}}) {
      SCOPED_TRACE(::testing::Message() << "OM2=" << om2 << ", level=" << config.level);
      GeRootModelPtr root;
      ASSERT_NO_FATAL_FAILURE(BuildGatherRoot(root));
      ASSERT_NO_FATAL_FAILURE(ConfigureGatherRoot(root, config));
      GraphNodePtr node;
      ASSERT_NO_FATAL_FAILURE(LoadGatherModel(resources.executor, root, graph_id++, om2, node));
      if (om2) {
        ASSERT_EQ(gert::GetGertModelExecutionType(*root->GetOm2ModelData()->models[0]),
                  gert::GertModelExecutionType::kDynamic);
      }
      ASSERT_NO_FATAL_FAILURE(gert::om2_test::CheckDeterministicWrites(acl, writes));
      if (om2 && config.level == 2) {
        ASSERT_NO_FATAL_FAILURE(RunSharedGatherModel(acl, root));
        acl.ClearDeterministicConfigStub();
      }
      // RT2 can keep pointers to the input tensors until the graph is unloaded.
      const GatherInputSlots inputs_by_shape{GatherInputs(kGatherDimensions[0]), GatherInputs(kGatherDimensions[1])};
      ASSERT_NO_FATAL_FAILURE(RunGatherSerial(acl, resources, node, config, writes, inputs_by_shape));
      ASSERT_EQ(resources.executor.UnloadGraph(root, node->GetGraphId()), SUCCESS);
    }
  }
}
/**
 * 用例描述：在线动态 source graph 的基础不支持配置在生成 SO 前返回内部校验结果。
 * 预置条件：无算子的动态直连图，默认非 AutoFuse 路径，无需编译或加载模型 SO。
 * 测试步骤：逐项配置冻结、实例数、内存策略/环境 3、4 及输入优化阈值，调用真实内部 CompileGraph（GraphManager 路径）。
 * 预期结果：返回含配置名的 145000/E10001，图未构建且可删除。
 */
TEST_F(Om2DynamicOnlineST, UnsupportedSourceOptionsAreRejectedBeforeSharedObjectGeneration) {
  ExpectRejectedSourceOptions({{"ge.exec.frozenInputIndexes", "0"},
                               {"ge.graphMaxParallelModelNum", "2"},
                               {"GE_USE_STATIC_MEMORY", "3"},
                               {"ge.exec.staticMemoryPolicy", "3"},
                               {"ge.exec.staticMemoryPolicy", "4"},
                               {"GE_USE_STATIC_MEMORY", "4"},
                               {"ge.exec.input_fusion_size", "1"},
                               {"event_sync_timeout", "1"}});
}

/**
 * 用例描述：在线动态 source graph 的通信标识和拓扑参数通过配置拦截层。
 * 预置条件：无通信算子的动态直连图，额外配置非法并行 mode=3 哨兵，避免生成 SO。
 * 测试步骤：逐项配置通信组、rank、rank 表和算法，调用真实内部 CompileGraph（GraphManager 路径）。
 * 预期结果：145000/E10001 只指向哨兵而不含通信键；仅验证检查层放行，不代表 SO 执行。
 */
TEST_F(Om2DynamicOnlineST, CommunicationParametersAreAcceptedBeforeSentinelRejection) {
  ExpectRejectedSourceOptions({{"ge.exec.hcomGrouplist", "group0"},
                               {"ge.exec.rankId", "0"},
                               {"ge.exec.rankMap", "0"},
                               {"ge.exec.rankTable", "0"},
                               {"ge.exec.rankTableAddr", "0"},
                               {"ge.exec.rankTableFile", "0"},
                               {"ge.exec.rankTableLen", "1"},
                               {"HCCL_algorithm", "0"}},
                              /*mode_sentinel=*/true);
}

/**
 * 用例描述：在线动态 source graph 的通信开关、通信阈值及零拷贝复用通过配置拦截层。
 * 预置条件：不含静态任务的动态直连图，以非法并行 mode=3 哨兵阻止后续 SO 生成。
 * 测试步骤：逐项配置通信超时、融合阈值、通信功能和复用开关，调用真实内部 CompileGraph（GraphManager 路径）。
 * 预期结果：145000/E10001 只指向哨兵而不含待验键；不据此宣称静态任务或 SO 执行通过。
 */
TEST_F(Om2DynamicOnlineST, CommunicationSwitchesAndReuseAreAcceptedBeforeSentinelRejection) {
  ExpectRejectedSourceOptions({{"ge.exec.hcclExecuteTimeOut", "1"},
                               {"ge.fusionTensorSize", "1"},
                               {"ge.exec.hcclFlag", "1"},
                               {"ge.exec.isUseHcom", "1"},
                               {"ge.hcomParallel", "1"},
                               {"ge.hcomMultiMode", "1"},
                               {"ge.exec.hccl_tailing_optimize", "1"},
                               {"ge.exec.reuseZeroCopyMemory", "1"}},
                              /*mode_sentinel=*/true);
}

/**
 * 用例描述：在线动态 source graph 拒绝未适配的并行模式和跨平台配置。
 * 预置条件：动态直连图，按本机 uname 选择异架构 CPU，逐项隔离多流环境变量。
 * 测试步骤：逐项配置模式、超时、多流、混合分档及异机 OS/CPU，调用真实内部 CompileGraph（GraphManager 路径）。
 * 预期结果：返回含配置名的 145000/E10001，图未构建且可删除。
 */
TEST_F(Om2DynamicOnlineST, ParallelModesAndPlatformsAreRejectedBeforeSharedObjectGeneration) {
  struct utsname host;
  ASSERT_EQ(uname(&host), 0);
  const std::string cpu = host.machine;
  const std::string foreign = (cpu == "aarch64" || cpu == "arm64") ? "x86_64" : "aarch64";
  ExpectRejectedSourceOptions({{"stream_sync_timeout", "1"},
                               {"ge.experiment.dynamicGraphParallelMode", "3"},
                               {"ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "1"},
                               {"ge.autoMultistreamParallelMode", "cv"},
                               {"ac_parallel_enable", "1"},
                               {"ge.compileHybridMode", "1"},
                               {"ge.host_env_os", "windows"},
                               {"ge.host_env_cpu", foreign.c_str()}});
}

/**
 * 用例描述：代编译的加载和带流首跑接口保持既有失败返回及在线动态 OM2 的错误详情。
 * 预置条件：动态直连图启用通信/复用及内存策略和环境 1、2，以非法 mode 为哨兵。
 * 测试步骤：分别直接 LoadGraph 和 RunGraphWithStreamAsync 触发编译，不执行 SO 路径。
 * 预期结果：两接口均返回 FAILED，ErrorManager 保留 E10001，图保持未构建，输出为空，图可删除。
 */
TEST_F(Om2DynamicOnlineST, LoadAndFirstStreamRunPreserveSourceOptionError) {
  GeRunningEnvFaker().InstallDefault();
  om2_test::ScopedEnvVar multi("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "");
  struct utsname host;
  ASSERT_EQ(uname(&host), 0);
  const std::string native = std::string(host.machine) == "aarch64" ? "arm64" : host.machine;
  for (const uint32_t id : {1005U, 1006U}) {
    const char *policy = id == 1005U ? "1" : "2";
    om2_test::ScopedEnvVar memory("GE_USE_STATIC_MEMORY", policy);
    auto graph = gert::ShareGraph::OnlyDataGraph({-1, 2, 3, 4}, {-1, 2, 3, 4});
    const std::map<AscendString, AscendString> options{{"ge.modelFormat", "7"},
                                                       {"ge.experiment.dynamicGraphParallelMode", "3"},
                                                       {"ge.exec.hcclFlag", "1"},
                                                       {"ge.exec.isUseHcom", "1"},
                                                       {"ge.hcomParallel", "1"},
                                                       {"ge.hcomMultiMode", "1"},
                                                       {"ge.exec.hccl_tailing_optimize", "1"},
                                                       {"ge.exec.reuseZeroCopyMemory", "1"},
                                                       {"ge.exec.staticMemoryPolicy", policy},
                                                       {"ge.autoMultistreamParallelMode", "default"},
                                                       {"ge.host_env_os", "linux"},
                                                       {"ge.host_env_cpu", native.c_str()}};
    ASSERT_EQ(session_->AddGraph(id, graph, options), SUCCESS);
    (void)ErrorManager::GetInstance().GetErrorMessage();
    std::vector<gert::Tensor> outputs;
    const auto status = id == 1005U ? session_->LoadGraph(id, {}, nullptr)
                                    : session_->RunGraphWithStreamAsync(id, nullptr, {}, outputs);
    EXPECT_EQ(status, FAILED);
    const auto message = ErrorManager::GetInstance().GetErrorMessage();
    EXPECT_NE(message.find("E10001"), std::string::npos);
    EXPECT_NE(message.find("ge.experiment.dynamicGraphParallelMode"), std::string::npos);
    EXPECT_EQ(message.find("ge.exec.staticMemoryPolicy"), std::string::npos);
    EXPECT_EQ(message.find("GE_USE_STATIC_MEMORY"), std::string::npos);
    EXPECT_FALSE(session_->impl_->GetBuildFlag(id));
    EXPECT_TRUE(outputs.empty());
    EXPECT_EQ(session_->RemoveGraph(id), SUCCESS);
  }
}
}  // namespace
}  // namespace ge
