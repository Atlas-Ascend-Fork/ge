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

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/env_path.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "ge/ge_api.h"
#include "graph/ge_context.h"
#include "framework/common/gert_model_data_utils.h"
#include "common/helper/om2/om2_utils.h"
#include "common/memory/tensor_trans_utils.h"
#include "common/path_utils.h"
#include "framework/common/helper/om2_package_helper.h"
#include "graph/execute/model_executor.h"
#include "runtime/om2/om2_model_manager.h"
#include "graph/ge_local_context.h"
#include "graph/manager/graph_manager.h"
#include "graph/manager/graph_manager_utils.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/graph.h"
#include "graph/op_desc.h"
#include "graph/utils/file_utils.h"
#include "init_ge.h"
#include "mmpa/mmpa_api.h"
#include "common/model/ge_root_model.h"
#include "ge/ge_api_v2.h"
#include "session/ge_session_impl.h"

#include "ge_runtime_stub/include/common/share_graph.h"
#include "ge_runtime_stub/include/faker/aicore_taskdef_faker.h"
#include "ge_runtime_stub/include/faker/ge_model_builder.h"

#include "om2_online_test_utils.h"

namespace ge {
namespace {

GeRootModelPtr CreateSimpleGeRootModel() {
  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  auto data_op = std::make_shared<OpDesc>("data1", "Data");
  data_op->AddInputDesc(GeTensorDesc(GeShape({2, 16}), FORMAT_ND, DT_FLOAT));
  data_op->AddOutputDesc(GeTensorDesc(GeShape({2, 16}), FORMAT_ND, DT_FLOAT));
  auto data_node = compute_graph->AddNode(data_op);

  auto output_op = std::make_shared<OpDesc>("output1", "NetOutput");
  output_op->AddInputDesc(GeTensorDesc(GeShape({2, 16}), FORMAT_ND, DT_FLOAT));
  auto output_node = compute_graph->AddNode(output_op);

  (void)ge::GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), output_node->GetInDataAnchor(0));

  auto ge_root_model = std::make_shared<GeRootModel>();
  (void)ge_root_model->Initialize(compute_graph);
  auto ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);
  return ge_root_model;
}
}  // namespace

class Om2OnlineSessionTest : public testing::Test {
 protected:
  void SetUp() override {
    test_work_dir_ = EnvPath().GetOrCreateCaseTmpPath("Om2OnlineSessionTest");
    setenv("ASCEND_WORK_PATH", test_work_dir_.c_str(), 1);
    const auto ascend_install_path = EnvPath().GetAscendInstallPath();
    setenv("ASCEND_HOME_PATH", ascend_install_path.c_str(), 1);
  }

  void TearDown() override {
    unsetenv("ASCEND_WORK_PATH");
    unsetenv("ASCEND_HOME_PATH");
    GetThreadLocalContext().SetGraphOption({});
    std::error_code ec;
    (void)std::filesystem::remove_all(test_work_dir_, ec);
  }

  std::string test_work_dir_;
};

// Test: OM2 online mode detection via graph option
TEST_F(Om2OnlineSessionTest, Om2ModeDetection) {
  GetThreadLocalContext().SetGraphOption({});
  EXPECT_FALSE(IsOm2OnlineMode());

  GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
  EXPECT_TRUE(IsOm2OnlineMode());

  GetThreadLocalContext().SetGraphOption({});
  EXPECT_FALSE(IsOm2OnlineMode());
}

// Test: GeRootModel OM2 data lifecycle
TEST_F(Om2OnlineSessionTest, GeRootModel_Om2DataLifecycle) {
  auto ge_root_model = CreateSimpleGeRootModel();
  ASSERT_NE(ge_root_model, nullptr);

  // Initially no OM2 data
  EXPECT_EQ(ge_root_model->GetOm2ModelData(), nullptr);

  // Set OM2 data
  auto om2_data = std::make_shared<gert::GertModelData>();
  gert::InitGertModelData(*om2_data);
  om2_data->models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  om2_data->constants->constants_data.emplace_back();
  om2_data->models[0]->model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  om2_data->models[0]->model_meta->model_name = gert::GertMakeStr("test_model");
  om2_data->models[0]->model_meta->work_size = 2048U;
  ge_root_model->SetOm2ModelData(om2_data);

  EXPECT_NE(ge_root_model->GetOm2ModelData(), nullptr);
  EXPECT_EQ(std::string(gert::GertGetStr(ge_root_model->GetOm2ModelData()->models[0]->model_meta->model_name)),
            "test_model");
  EXPECT_EQ(ge_root_model->GetOm2ModelData()->models[0]->model_meta->work_size, 2048U);

  // Clear OM2 data
  ge_root_model->SetOm2ModelData(nullptr);
  EXPECT_EQ(ge_root_model->GetOm2ModelData(), nullptr);
}

// Test: GertModelData structure integrity
TEST_F(Om2OnlineSessionTest, Om2ModelData_StructureIntegrity) {
  gert::GertModelData model_data;
  gert::InitGertModelData(model_data);
  model_data.models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  model_data.constants->constants_data.emplace_back();
  model_data.models[0]->runtime = std::make_unique<gert::GertModelDataRuntime>();
  model_data.models[0]->model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  model_data.models[0]->constants_config = std::make_unique<gert::GertModelDataConstantsConfig>();
  model_data.constants->constants_data[0] = std::make_unique<gert::GertModelDataFile>();

  model_data.models[0]->runtime->so_artifact.file_name = gert::GertMakeStr("libtest.so");
  const std::string so_bytes(
      "\x7f"
      "ELF",
      4);
  model_data.models[0]->runtime->so_artifact.data = gert::GertMakeFileData(so_bytes.data(), so_bytes.size());
  model_data.models[0]->runtime->so_artifact.data_size = 4U;

  // Populate model meta
  model_data.models[0]->model_meta->model_name = gert::GertMakeStr("test_model");
  model_data.models[0]->model_meta->work_size = 4096U;

  gert::GertModelDataFile kernel;
  kernel.file_name = gert::GertMakeStr("test_kernel");
  auto kbuf = std::make_unique<uint8_t[]>(3);
  kbuf[0] = 0x01;
  kbuf[1] = 0x02;
  kbuf[2] = 0x03;
  kernel.data = ge::ReadonlyByteBuffer(kbuf.release(), ge::ConditionalDeleter{true});
  kernel.data_size = 3U;
  model_data.kernels->binaries.push_back(std::make_unique<gert::GertModelDataFile>(std::move(kernel)));

  auto wbuf = std::make_unique<uint8_t[]>(4);
  wbuf[0] = 0xAA;
  wbuf[1] = 0xBB;
  wbuf[2] = 0xCC;
  wbuf[3] = 0xDD;
  model_data.constants->constants_data[0]->data = ge::ReadonlyByteBuffer(wbuf.release(), ge::ConditionalDeleter{true});
  model_data.constants->constants_data[0]->data_size = 4U;
  model_data.models[0]->constants_config->internal_weight_size = 4U;

  EXPECT_EQ(std::string(gert::GertGetStr(model_data.models[0]->runtime->so_artifact.file_name)), "libtest.so");
  EXPECT_EQ(model_data.models[0]->runtime->so_artifact.data_size, 4U);
  EXPECT_EQ(model_data.models[0]->model_meta->work_size, 4096U);
  EXPECT_EQ(model_data.kernels->binaries.size(), 1U);
  EXPECT_EQ(std::string(gert::GertGetStr(model_data.kernels->binaries[0]->file_name)), "test_kernel");
  EXPECT_EQ(model_data.constants->constants_data[0]->data_size, 4U);
  EXPECT_EQ(model_data.models[0]->constants_config->internal_weight_size, 4U);
}

// Test: Multiple GeRootModel instances with OM2 data
TEST_F(Om2OnlineSessionTest, MultipleGeRootModels_IndependentOm2Data) {
  auto model1 = CreateSimpleGeRootModel();
  auto model2 = CreateSimpleGeRootModel();
  ASSERT_NE(model1, nullptr);
  ASSERT_NE(model2, nullptr);

  auto data1 = std::make_shared<gert::GertModelData>();
  gert::InitGertModelData(*data1);
  data1->models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  data1->constants->constants_data.emplace_back();
  data1->models[0]->model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  data1->models[0]->model_meta->model_name = gert::GertMakeStr("model_1");
  model1->SetOm2ModelData(data1);

  auto data2 = std::make_shared<gert::GertModelData>();
  gert::InitGertModelData(*data2);
  data2->models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  data2->constants->constants_data.emplace_back();
  data2->models[0]->model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  data2->models[0]->model_meta->model_name = gert::GertMakeStr("model_2");
  model2->SetOm2ModelData(data2);

  EXPECT_NE(model1->GetOm2ModelData(), nullptr);
  EXPECT_NE(model2->GetOm2ModelData(), nullptr);
  EXPECT_EQ(std::string(gert::GertGetStr(model1->GetOm2ModelData()->models[0]->model_meta->model_name)), "model_1");
  EXPECT_EQ(std::string(gert::GertGetStr(model2->GetOm2ModelData()->models[0]->model_meta->model_name)), "model_2");

  // Clearing one doesn't affect the other
  model1->SetOm2ModelData(nullptr);
  EXPECT_EQ(model1->GetOm2ModelData(), nullptr);
  EXPECT_NE(model2->GetOm2ModelData(), nullptr);
}

// Test: GertModelData shared_ptr semantics (Fork scenario)
TEST_F(Om2OnlineSessionTest, Om2ModelData_SharedPtrFork) {
  auto ge_root_model = CreateSimpleGeRootModel();
  ASSERT_NE(ge_root_model, nullptr);

  auto om2_data = std::make_shared<gert::GertModelData>();
  gert::InitGertModelData(*om2_data);
  om2_data->models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  om2_data->constants->constants_data.emplace_back();
  om2_data->models[0]->model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  om2_data->models[0]->constants_config = std::make_unique<gert::GertModelDataConstantsConfig>();
  om2_data->constants->constants_data[0] = std::make_unique<gert::GertModelDataFile>();
  om2_data->models[0]->model_meta->model_name = gert::GertMakeStr("shared_model");
  auto wbuf2 = std::make_unique<uint8_t[]>(3);
  wbuf2[0] = 0x01;
  wbuf2[1] = 0x02;
  wbuf2[2] = 0x03;
  om2_data->constants->constants_data[0]->data = ge::ReadonlyByteBuffer(wbuf2.release(), ge::ConditionalDeleter{true});
  om2_data->constants->constants_data[0]->data_size = 3U;
  om2_data->models[0]->constants_config->internal_weight_size = 3U;
  ge_root_model->SetOm2ModelData(om2_data);

  auto forked_data = om2_data;

  EXPECT_NE(ge_root_model->GetOm2ModelData(), nullptr);
  EXPECT_EQ(std::string(gert::GertGetStr(forked_data->models[0]->model_meta->model_name)), "shared_model");
  EXPECT_EQ(forked_data->constants->constants_data[0]->data_size, 3U);
  EXPECT_EQ(forked_data->models[0]->constants_config->internal_weight_size, 3U);

  // Both point to the same data
  EXPECT_EQ(ge_root_model->GetOm2ModelData().get(), forked_data.get());
}

TEST_F(Om2OnlineModelExecutorTest, LoadAndUnload_Success) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  compute_graph->SetGraphUnknownFlag(true);
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 5001;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

/**
 * 用例描述：AddGraph 与 LoadGraph 均传入 ge.modelFormat=7 且不调用 RemoveGraph 时，
 *           Finalize 逐图清理仍走 OM2 卸载
 * 预置条件：
 *   1. GraphNode 的 Options 已带 ge.modelFormat=7（模拟 AddGraph 设置）
 *   2. GeRootModel 已携带 GertModelData
 * 测试步骤：
 *   1. LoadGraph 再次传入 ge.modelFormat=7（退出时 option_recover_guard 会从图选项删除该键）
 *   2. 清空全局图选项，模拟 InnerSession::Finalize 中 UpdateGlobalSessionContext 后不含该键
 *   3. 不调用 RemoveGraph，直接调用 GraphManager::Finalize
 * 预期结果：
 *   1. LoadGraph 后图选项不再包含 ge.modelFormat
 *   2. Finalize 依据 GertModelData 走 OM2 卸载，OM2 模型被清理
 */
TEST_F(Om2OnlineModelExecutorTest, Finalize_Om2OptionErasedByLoadGraph_UsesOm2Unload) {
  GraphOptionsGuard guard;

  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  GraphManager graph_manager;
  ASSERT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);

  const GraphId graph_id = 5002U;
  auto compute_graph = std::make_shared<ComputeGraph>("om2_finalize_graph");
  compute_graph->SetGraphUnknownFlag(true);
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  ASSERT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);
  ge_root_model->SetOm2ModelData(std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_)));

  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetGraph(std::make_shared<ge::Graph>(GraphUtilsEx::CreateGraphFromComputeGraph(compute_graph)));
  graph_node->SetOptions({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
  graph_manager.AddGraphNode(graph_id, graph_node);

  const std::map<AscendString, AscendString> load_options = {
      {"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2).c_str()}};
  ASSERT_EQ(graph_manager.LoadGraph(graph_id, load_options, nullptr), SUCCESS);
  ASSERT_TRUE(graph_node->GetLoadFlag());
  const auto model_id = ge_root_model->GetModelId();
  ASSERT_NE(model_id, INVALID_MODEL_ID);
  ASSERT_NE(Om2ModelManager::GetInstance().GetModelExecutor(model_id), nullptr);
  EXPECT_EQ(graph_node->GetOptions().count("ge.modelFormat"), 0U);

  GetThreadLocalContext().SetGraphOption({});
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
  EXPECT_EQ(Om2ModelManager::GetInstance().GetModelExecutor(model_id), nullptr);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

/**
 * 用例描述：OM2 online 模式允许静态模型的加载和卸载（host 输入由模型 SO 原生消化）
 * 预置条件：
 *   1. 设置 ge.modelFormat=7
 *   2. 构造一个静态 GeRootModel（不设置 Unknown 标志）并挂载 OM2 模型数据
 * 测试步骤：
 *   1. 调用 ModelExecutor::LoadGraph
 *   2. 调用 ModelExecutor::RunGraph，输入位于 host 内存
 *   3. 调用 ModelExecutor::UnloadGraph
 * 预期结果：
 *   1. 三个接口均返回 SUCCESS
 */
TEST_F(Om2OnlineModelExecutorTest, StaticModel_LoadRunUnload_Success) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("static_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  ASSERT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 5014U;
  GraphNodePtr graph_node = std::make_shared<GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  std::vector<uint8_t> data(16U, 0U);
  gert::Tensor host_input;
  host_input.SetPlacement(gert::kOnHost);
  host_input.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnHost));
  gert::Tensor output;
  output.SetPlacement(gert::kOnDeviceHbm);
  output.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));
  std::vector<gert::Tensor> inputs;
  inputs.push_back(std::move(host_input));
  std::vector<gert::Tensor> outputs;
  outputs.push_back(std::move(output));
  EXPECT_EQ(model_executor.RunGraph(graph_node, graph_id, inputs, outputs), SUCCESS);

  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, RunGraph_Success) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5002;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  std::vector<uint8_t> data(16U, 0U);
  gert::Tensor input;
  input.SetPlacement(gert::kOnDeviceHbm);
  input.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));

  gert::Tensor output;
  output.SetPlacement(gert::kOnDeviceHbm);
  output.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));

  std::vector<gert::Tensor> inputs;
  inputs.push_back(std::move(input));
  std::vector<gert::Tensor> outputs;
  outputs.push_back(std::move(output));
  EXPECT_EQ(model_executor.RunGraph(graph_node, graph_id, inputs, outputs), SUCCESS);

  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, RunGraph_EmptyOutputs_PrepareOm2Outputs) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5003;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  std::vector<uint8_t> data(16U, 0U);
  gert::Tensor input;
  input.SetPlacement(gert::kOnDeviceHbm);
  input.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));

  std::vector<gert::Tensor> inputs;
  inputs.push_back(std::move(input));
  std::vector<gert::Tensor> outputs;
  EXPECT_EQ(model_executor.RunGraph(graph_node, graph_id, inputs, outputs), SUCCESS);
  EXPECT_EQ(outputs.size(), 1U);

  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, RunGraph_HostInput_Success) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5004;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  gert::Tensor host_input;
  host_input.SetPlacement(gert::kOnHost);
  std::vector<uint8_t> data(16U, 0U);
  host_input.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnHost));

  gert::Tensor output;
  output.SetPlacement(gert::kOnDeviceHbm);
  output.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));

  std::vector<gert::Tensor> inputs;
  inputs.push_back(std::move(host_input));
  std::vector<gert::Tensor> outputs;
  outputs.push_back(std::move(output));
  EXPECT_EQ(model_executor.RunGraph(graph_node, graph_id, inputs, outputs), SUCCESS);

  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, RunGraph_NotLoaded_ReturnsGraphNotExist) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5005;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  std::vector<gert::Tensor> inputs(1);
  std::vector<gert::Tensor> outputs(1);
  EXPECT_EQ(model_executor.RunGraph(graph_node, graph_id, inputs, outputs), GE_GRAPH_GRAPH_NOT_EXIST);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, UnloadGraph_NotLoaded_ReturnsSuccess) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5006;
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, DumpDebugJSONPrint_ReturnsUnsupported) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  AscendString json_result;
  EXPECT_EQ(model_executor.DumpDebugJSONPrint(1U, 1U, 0U, json_result), GE_GRAPH_UNSUPPORTED);
}

TEST_F(Om2OnlineModelExecutorTest, PaRemapped_ReturnsUnsupported) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(1U);
  graph_node->SetGeRootModel(std::make_shared<GeRootModel>());

  std::vector<std::pair<uint64_t, uint64_t>> cross_ranges;
  EXPECT_EQ(model_executor.PaRemapped(graph_node, 0U, 0U, 0U, cross_ranges), GE_GRAPH_UNSUPPORTED);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, RunGraphWithStream_Om2Mode_Success) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5007;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);
  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  GeTensorDesc input_desc(GeShape({1, 4}), FORMAT_ND, DT_FLOAT);
  input_desc.SetPlacement(kPlacementDevice);
  GeTensorDesc output_desc(GeShape({1, 4}), FORMAT_ND, DT_FLOAT);
  output_desc.SetPlacement(kPlacementDevice);
  std::vector<uint8_t> input_data(16U, 0U);
  std::vector<uint8_t> output_data(16U, 0U);
  std::vector<GeTensor> inputs{GeTensor(input_desc, input_data.data(), input_data.size())};
  std::vector<GeTensor> outputs{GeTensor(output_desc, output_data.data(), output_data.size())};

  EXPECT_EQ(model_executor.RunGraphWithStream(graph_node, graph_id, nullptr, inputs, outputs), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, ExecuteGraphWithStream_Om2Mode_Success) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5008;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);
  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  std::vector<uint8_t> data(16U, 0U);
  gert::Tensor input;
  input.SetPlacement(gert::kOnDeviceHbm);
  input.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));

  gert::Tensor output;
  output.SetPlacement(gert::kOnDeviceHbm);
  output.SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));

  std::vector<gert::Tensor> inputs;
  inputs.push_back(std::move(input));
  std::vector<gert::Tensor> outputs;
  outputs.push_back(std::move(output));

  EXPECT_EQ(model_executor.ExecuteGraphWithStream(graph_node, graph_id, nullptr, inputs, outputs), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

void PrepareOm2AsyncGraph(ModelExecutor &executor, const std::string &so_path, GraphId graph_id,
                          GraphNodePtr &graph_node) {
  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  compute_graph->SetGraphUnknownFlag(true);
  auto root = std::make_shared<GeRootModel>();
  ASSERT_EQ(root->Initialize(compute_graph), SUCCESS);
  auto model = std::make_shared<GeModel>();
  model->SetGraph(compute_graph);
  root->SetSubgraphInstanceNameToModel(compute_graph->GetName(), model);
  graph_node = std::make_shared<GraphNode>(graph_id);
  graph_node->SetGeRootModel(root);
  root->SetOm2ModelData(std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(so_path)));
  ASSERT_EQ(executor.LoadGraph(root, graph_node), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, RunThread_Om2ModeReportsSuccessAndOutputThroughCallback) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();
  std::promise<std::pair<Status, size_t>> callback_promise;
  auto callback_future = callback_promise.get_future();
  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  const GraphId graph_id = 5009;
  GraphNodePtr graph_node;
  ASSERT_NO_FATAL_FAILURE(PrepareOm2AsyncGraph(model_executor, fake_so_path_, graph_id, graph_node));

  auto run_args = std::make_shared<RunArgs>();
  run_args->graph_node = graph_node;
  run_args->graph_id = graph_id;
  run_args->session_id = 0;
  run_args->error_context = error_message::ErrorManagerContext{};
  run_args->input_tensor = std::vector<gert::Tensor>(1U);
  run_args->context = GetThreadLocalContext();
  run_args->callback = [&callback_promise](Status status, std::vector<gert::Tensor> &outputs) {
    callback_promise.set_value({status, outputs.size()});
  };
  graph_node->Lock();
  model_executor.StartRunThread();
  const auto push_status = model_executor.PushRunArgs(run_args);
  if (push_status != SUCCESS) {
    graph_node->Unlock();
  }
  const auto wait_status =
      push_status == SUCCESS ? callback_future.wait_for(std::chrono::seconds(5)) : std::future_status::timeout;
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  ASSERT_EQ(push_status, SUCCESS);
  ASSERT_EQ(wait_status, std::future_status::ready);
  const auto result = callback_future.get();
  EXPECT_EQ(result.first, SUCCESS);
  EXPECT_EQ(result.second, 1U);
}

TEST_F(Om2OnlineModelExecutorTest, LoadGraph_ExternalConstAndFeatureMemory) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = std::make_shared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = std::make_shared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = std::make_shared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 5010;
  GraphNodePtr graph_node = std::make_shared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  std::vector<uint8_t> const_mem(16U, 0U);
  std::vector<uint8_t> feature_mem(1024U, 0U);
  graph_node->SetConstMemoryBase(const_mem.data(), const_mem.size());
  graph_node->SetFeatureMemoryBase(feature_mem.data(), feature_mem.size());

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(Om2OnlineModelExecutorTest, GetCompiledModel_Om2Mode_Success) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();

  GraphManager graph_manager;
  const GraphId graph_id = 5012;
  const auto ge_root_model = CreateSimpleGeRootModel();
  ASSERT_NE(ge_root_model, nullptr);

  auto graph_node = std::make_shared<GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetOptions({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
  graph_node->SetBuildFlag(true);
  graph_manager.AddGraphNode(graph_id, graph_node);

  const auto om2_model_data = std::make_shared<gert::GertModelData>();
  gert::InitGertModelData(*om2_model_data);
  om2_model_data->models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  om2_model_data->constants->constants_data.emplace_back();
  om2_model_data->models[0]->model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  om2_model_data->models[0]->constants_config = std::make_unique<gert::GertModelDataConstantsConfig>();
  om2_model_data->models[0]->debug = std::make_unique<gert::GertModelDataDebug>();
  om2_model_data->models[0]->model_meta->model_name = gert::GertMakeStr("om2_st_model");
  om2_model_data->models[0]->debug->visual_json =
      gert::GertMakeStr(R"({"format":"ge_visual_json","format_version":1})");
  ge_root_model->SetOm2ModelData(om2_model_data);

  ModelBufferData model_buffer;
  EXPECT_EQ(graph_manager.GetCompiledModel(graph_id, model_buffer), SUCCESS);
  ASSERT_NE(model_buffer.data, nullptr);
  EXPECT_GT(model_buffer.length, 0U);
}

/**
 * 用例描述：测试创建 Session 时 options 中 ge.exec.disableReuseMemory 为非法值的参数校验
 * 预置条件：
 *   1. GEInitialize 已成功执行
 * 测试步骤：
 *   1. 构造 session options，注入 ge.exec.disableReuseMemory=100（合法值仅为 0/1）
 *   2. 构造 ge::Session 对象
 * 预期结果：
 *   1. Session 创建失败，GetSessionId 保持 0，并上报 disableReuseMemory 非法错误码
 * 注意：本用例置于本文件末尾——Session 初始化失败路径会在全局留下状态残留
 *      （InnerSession::Initialize 在参数校验失败前已创建 UserGraphsManager 等组件），
 *      可能影响同进程后续用例，故必须作为本 target 的最后一个用例执行。
 */
TEST(SessionOptionInvalidTest, disable_reuse_memory_invalid) {
  std::map<std::string, std::string> options;
  options[ge::OPTION_EXEC_DEVICE_ID] = "0";
  EXPECT_EQ(ge::GEInitialize(options), ge::SUCCESS);

  std::map<std::string, std::string> session_options;
  session_options["ge.exec.disableReuseMemory"] = "100";
  ge::Session session(session_options);
  EXPECT_EQ(session.GetSessionId(), 0U);
  EXPECT_EQ(ge::GEFinalize(), ge::SUCCESS);
}

}  // namespace ge
