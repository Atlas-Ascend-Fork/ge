/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include "mockcpp/mockcpp.hpp"
#include "framework/runtime/om2_model_executor.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/utils/graph_utils_ex.h"
#include <atomic>
#include <algorithm>
#include <mutex>
#include <future>
#include <chrono>
#include <condition_variable>
#include <fstream>

#include "macro_utils/dt_public_scope.h"
#include "depends/ascendcl/src/ascendcl_stub.h"
#include "graph/load/graph_loader.h"
#include "graph/execute/model_executor.h"
#include "graph/manager/graph_manager.h"
#include "graph/manager/active_memory_allocator.h"
#include "graph/manager/mem_manager.h"
#include "graph/manager/graph_var_manager.h"
#include "graph/load/model_manager/model_manager.h"
#include "graph/load/model_manager/model_utils.h"
#include "runtime/om2/om2_model_manager.h"
#include "graph/op_so_bin.h"
#include "graph/op_kernel_bin.h"
#include "compiler/graph/build/graph_compile_summary_impl.h"
#include "tests/ge/ut/ge/graph/passes/graph_builder_utils.h"
#include "base/common/model/external_allocator_manager.h"
#include "graph/ge_context.h"
#include "hcom/hcom_topo_info.h"
#include "executor/ge_executor.h"
#include "graph_metadef/common/ge_common/util.h"
#include "graph/custom_op_factory.h"
#include "framework/om2/model_data/gert_model_data.h"
#include "framework/common/gert_model_data_utils.h"
#include "common/helper/om2/om2_utils.h"
#include "common/memory/tensor_trans_utils.h"
#include "common/env_path.h"
#include "common/path_utils.h"
#include "mmpa/mmpa_api.h"

using namespace std;

namespace ge {
namespace {
class GraphOptionsGuard {
 public:
  GraphOptionsGuard() : graph_options_(GetThreadLocalContext().GetAllGraphOptions()) {}
  ~GraphOptionsGuard() {
    GetThreadLocalContext().SetGraphOption(graph_options_);
  }

 private:
  std::map<std::string, std::string> graph_options_;
};

void EnableOm2OnlineMode() {
  GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
}

static const std::string fake_om2_so_src = R"(
#include <cstddef>
#include <cstdint>

typedef void* aclmdlRI;
typedef void* aclrtStream;
typedef void* aclrtEvent;
typedef void* aclrtLabel;
typedef void* aclrtNotify;

struct GertModelLoadConfig {
  uint64_t struct_size;
  const char **bin_files;
  const void **bin_data;
  uint64_t *bin_size;
  uint64_t bin_num;
  void **constants;
  void **var_addrs;
  void *work_ptr;
  uint64_t *session_id;
  uint64_t model_id;
  void *instance_handle;
  void *executor_handle = nullptr;
  const struct GertModelLoadCallbacks *callbacks;
  int64_t priority;
  aclmdlRI external_rt_model = nullptr;
  aclrtStream *external_streams = nullptr;
  uint64_t external_stream_num = 0;
  aclrtEvent *external_events = nullptr;
  uint64_t external_event_num = 0;
  aclrtLabel *external_labels = nullptr;
  uint64_t external_label_num = 0;
  aclrtNotify *external_notifies = nullptr;
  uint64_t external_notify_num = 0;
};

struct GertModelRunConfig {
  uint64_t struct_size;
  uint64_t input_count;
  void **input_data;
  uint64_t output_count;
  void **output_data;
  uint64_t stream_sync_timeout_ms;
  const struct GertModelRunCallbacks *run_callbacks = nullptr;
};

struct GertModelUnloadConfig {
  uint64_t struct_size;
};

struct GertModelLoadOutput {
  uint64_t struct_size;
};

struct GertModelRunOutput {
  uint64_t struct_size;
};

struct GertModelUnloadOutput {
  uint64_t struct_size;
};

extern "C" {
int GertModelLoad(const struct GertModelLoadConfig *config, void **model_handle, struct GertModelLoadOutput *output) {
  if (model_handle) *model_handle = (void *)0x1;
  return 0;
}

int GertModelRunAsync(void *model_handle, void *stream, const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  return 0;
}

int GertModelRun(void *model_handle, const struct GertModelRunConfig *config, struct GertModelRunOutput *output) {
  return 0;
}

int GertModelUnload(void *model_handle, const struct GertModelUnloadConfig *config, struct GertModelUnloadOutput *output) { return 0; }
}
)";

std::string MakeFakeOm2SoSource() {
  return fake_om2_so_src;
}

std::vector<uint8_t> ReadFileBytes(const std::string &path) {
  std::ifstream ifs(path, std::ios::binary | std::ios::ate);
  if (!ifs.is_open()) {
    return {};
  }
  const auto size = ifs.tellg();
  ifs.seekg(0, std::ios::beg);
  std::vector<uint8_t> data(static_cast<size_t>(size));
  ifs.read(reinterpret_cast<char *>(data.data()), size);
  return data;
}

gert::GertModelData MakeOm2ModelDataWithFakeSo(const std::string &so_path) {
  gert::GertModelData model_data;
  gert::InitGertModelData(model_data);
  auto &model = *model_data.models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  model.model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  model.constants_config = std::make_unique<gert::GertModelDataConstantsConfig>();
  model.runtime = std::make_unique<gert::GertModelDataRuntime>();
  model_data.constants = std::make_unique<gert::GertModelDataConstants>();
  model_data.constants->constants_data.emplace_back(std::make_unique<gert::GertModelDataFile>());
  model.debug = std::make_unique<gert::GertModelDataDebug>();
  model_data.manifest = std::make_unique<gert::GertModelDataManifest>();
  model.model_meta->model_name = gert::GertMakeStr("test_model");
  model.model_meta->work_size = 1024U;

  gert::GertTensorDesc input_desc;
  input_desc.name = gert::GertMakeStr("input");
  input_desc.data_type = ge::DT_FLOAT;
  input_desc.shape = {1, 4};
  input_desc.size = 16U;
  model.model_meta->input_desc.push_back(std::move(input_desc));
  gert::GertTensorDesc input_desc_v2;
  input_desc_v2.name = gert::GertMakeStr("input");
  input_desc_v2.data_type = ge::DT_FLOAT;
  input_desc_v2.shape = {1, 4};
  input_desc_v2.size = 16U;
  model.model_meta->input_desc_v2.push_back(std::move(input_desc_v2));

  gert::GertTensorDesc output_desc;
  output_desc.name = gert::GertMakeStr("output");
  output_desc.data_type = ge::DT_FLOAT;
  output_desc.shape = {1, 4};
  output_desc.size = 16U;
  model.model_meta->output_desc.push_back(std::move(output_desc));
  gert::GertTensorDesc output_desc_v2;
  output_desc_v2.name = gert::GertMakeStr("output");
  output_desc_v2.data_type = ge::DT_FLOAT;
  output_desc_v2.shape = {1, 4};
  output_desc_v2.size = 16U;
  model.model_meta->output_desc_v2.push_back(std::move(output_desc_v2));

  auto so_bytes = ReadFileBytes(so_path);
  model.runtime->so_artifact.file_name = gert::GertMakeStr("libtest_model_om2.so");
  model.runtime->so_artifact.data = gert::GertMakeFileData(so_bytes.data(), so_bytes.size());
  model.runtime->so_artifact.data_size = so_bytes.size();

  return model_data;
}

gert::GertModelData MakeMinimalOm2ModelData(size_t work_size = 1024U, size_t tensor_size = 16U) {
  gert::GertModelData model_data;
  gert::InitGertModelData(model_data);
  auto &model = *model_data.models.emplace_back(std::make_unique<gert::GertModelDataModel>());
  model.model_meta = std::make_unique<gert::GertModelDataModelMeta>();
  model.constants_config = std::make_unique<gert::GertModelDataConstantsConfig>();
  model.runtime = std::make_unique<gert::GertModelDataRuntime>();
  model_data.constants = std::make_unique<gert::GertModelDataConstants>();
  model_data.constants->constants_data.emplace_back(std::make_unique<gert::GertModelDataFile>());
  model.debug = std::make_unique<gert::GertModelDataDebug>();
  model_data.manifest = std::make_unique<gert::GertModelDataManifest>();
  model.model_meta->model_name = gert::GertMakeStr("om2_ut_model");
  model.model_meta->work_size = work_size;

  gert::GertTensorDesc input_desc;
  input_desc.name = gert::GertMakeStr("input0");
  input_desc.data_type = DT_FLOAT;
  input_desc.format = FORMAT_ND;
  input_desc.shape = {1, 4};
  input_desc.size = tensor_size;
  model.model_meta->input_desc.push_back(std::move(input_desc));

  gert::GertTensorDesc output_desc;
  output_desc.name = gert::GertMakeStr("output0");
  output_desc.data_type = DT_FLOAT;
  output_desc.format = FORMAT_ND;
  output_desc.shape = {1, 4};
  output_desc.size = tensor_size;
  model.model_meta->output_desc.push_back(std::move(output_desc));
  return model_data;
}

class ExternalAllocatorUtStub : public Allocator {
 public:
  MemBlock *Malloc(size_t size) override {
    block_ = new (std::nothrow) MemBlock(*this, &mem, size);
    return block_;
  }
  MemBlock *MallocAdvise(size_t size, void *addr) override {
    block_ = new (std::nothrow) MemBlock(*this, &mem, size);
    advise_cnt++;
    return block_;
  }
  void Free(MemBlock *block) override {
    delete block;
    if (block == block_) {
      block_ = nullptr;
    }
  }
  MemBlock *GetBlockAddr() {
    return block_;
  }
  uint64_t GetAdviseCnt() {
    return advise_cnt;
  }

 private:
  uint64_t mem = 0;
  MemBlock *block_{nullptr};
  uint64_t advise_cnt = 0U;
};

ge::ComputeGraphPtr CreateGraphWithConstOutput() {
  ge::ut::GraphBuilder builder("graph");
  auto data = builder.AddNode("data1", "Data", 1, 1);
  auto netoutput = builder.AddNode("Node_Output", "NetOutput", 1, 0);
  builder.AddDataEdge(data, 0, netoutput, 0);
  data->GetOpDesc()->SetOutputOffset({1});
  netoutput->GetOpDesc()->SetInputOffset({1});
  return builder.GetGraph();
}

void CreateSummaryCompiledModel(GraphNodePtr &graph_node, GeModelPtr &ge_model, GeRootModelPtr &ge_root_model,
                                bool has_p2p = true) {
  auto compute_graph = CreateGraphWithConstOutput();
  ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  auto flow_root_compute_graph = MakeShared<ComputeGraph>("test_graph");
  flow_root_compute_graph->SetAllSubgraphs({compute_graph});

  AttrUtils::SetStr(compute_graph, "_split_logic_stream_2_origin_logic_stream", "");

  ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);
  ge_root_model->SetModelId(1U);

  GraphId graph_id = 1;
  graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetComputeGraph(compute_graph);

  AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, 512);
  AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, 1024);
  AttrUtils::SetInt(ge_model, ATTR_MODEL_ZERO_COPY_MEMORY_SIZE, 0);
  AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1);
  AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, 2);
  if (has_p2p) {
    AttrUtils::SetInt(ge_model, ATTR_MODEL_P2P_MEMORY_SIZE, 1024);
  }

  uint64_t mem = 0UL;
  std::vector<std::vector<int64_t>> sub_mem_infos;
  std::vector<int64_t> sub_mem_offset;
  sub_mem_offset.emplace_back(0x2U);             // mem_type RT_MEMORY_HBM 0x2U
  sub_mem_offset.emplace_back((int64_t)(&mem));  // mem_offset_base
  sub_mem_offset.emplace_back(sizeof(mem));      // mem_size
  sub_mem_offset.emplace_back(1UL);              // is_fixed_addr_prior
  sub_mem_infos.emplace_back(sub_mem_offset);
  AttrUtils::SetListListInt(ge_model, ATTR_MODEL_SUB_MEMORY_INFO, sub_mem_infos);

  std::map<std::string, std::string> graph_options;
  graph_options.emplace(ge::OPTION_FEATURE_BASE_REFRESHABLE, "1");
  GetThreadLocalContext().SetGraphOption(graph_options);
  graph_node->SetOptions(graph_options);
}
}  // namespace
class UtestModelExecutorTest : public testing::Test {
 protected:
  void SetUp() {}
  void TearDown() {
    EXPECT_TRUE(ModelManager::GetInstance().model_map_.empty());
    EXPECT_TRUE(ModelManager::GetInstance().hybrid_model_map_.empty());
  }
};

TEST_F(UtestModelExecutorTest, test_get_total_memory_size) {
  ModelExecutor model_executor;
  size_t free_mem = 0U;
  size_t total_mem_size = 0;
  EXPECT_EQ(model_executor.GetDeviceMemorySize(free_mem, total_mem_size), SUCCESS);
  EXPECT_EQ(total_mem_size, 128UL * 1024UL * 1024UL);
}

TEST_F(UtestModelExecutorTest, test_load_graph_sync) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  graph_node->SetAsync(false);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_load_graph_async) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  Graph graph("test_graph");
  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());
  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 1001;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  graph_node->SetAsync(true);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_recover_graph) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  Graph graph("test_graph");
  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 1001;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  graph_node->SetAsync(true);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  GeExecutor ge_executor;
  EXPECT_EQ(ge_executor.RecoverAllModel(0), SUCCESS);

  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_load_graph_failed) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  Graph graph("test_graph");
  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  graph_node->SetAsync(true);

  // GeModel is null, DavinciModel::Assign will return FAILED
  setenv(kEnvGeuseStaticMemory.c_str(), "1", true);
  EXPECT_NE(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);  // GeModel is null
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  unsetenv(kEnvGeuseStaticMemory.c_str());
}

TEST_F(UtestModelExecutorTest, test_check_and_release_stream_success) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();
  model_executor.AddGraphNode(0, nullptr);
  uint32_t graph_num = 4;
  for (uint32_t i = 1; i < graph_num; i++) {
    GraphId graph_id = i;
    string graph_name = "test_graph" + to_string(graph_id);

    auto compute_graph = MakeShared<ComputeGraph>(graph_name);
    GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
    EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
    ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());

    GeModelPtr ge_model = MakeShared<GeModel>();
    ge_model->SetGraph(compute_graph);
    ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

    GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
    graph_node->SetGeRootModel(ge_root_model);
    graph_node->SetLoadFlag(true);
    graph_node->SetAsync(false);

    uint32_t stream_num_dev_avail = 0;
    switch (graph_id) {
      case 1: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        break;
      }
      case 2: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        (void)aclrtGetStreamAvailableNum(&stream_num_dev_avail);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, stream_num_dev_avail + 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        break;
      }
      case 3: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
        break;
      }
      default:
        break;
    }
  }

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_check_and_release_stream_failed) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();
  model_executor.AddGraphNode(0, nullptr);

  uint32_t graph_num = 4;
  for (uint32_t i = 1; i < graph_num; i++) {
    GraphId graph_id = i;
    string graph_name = "test_graph" + to_string(graph_id);

    auto compute_graph = MakeShared<ComputeGraph>(graph_name);
    GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
    EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
    ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());
    GeModelPtr ge_model = MakeShared<GeModel>();
    ge_model->SetGraph(compute_graph);
    ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

    GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
    graph_node->SetGeRootModel(ge_root_model);
    graph_node->SetLoadFlag(true);
    graph_node->SetAsync(false);

    uint32_t stream_num_dev_avail = 0;
    switch (graph_id) {
      case 1: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        break;
      }
      case 2: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        (void)aclrtGetStreamAvailableNum(&stream_num_dev_avail);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, stream_num_dev_avail + 32));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), FAILED);
        break;
      }
      case 3: {
        (void)aclrtGetStreamAvailableNum(&stream_num_dev_avail);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_STREAM_NUM, stream_num_dev_avail + 32));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), FAILED);
        break;
      }
      default:
        break;
    }
  }

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_check_and_release_event_success) {
  dlog_setlevel(GE_MODULE_NAME, DLOG_DEBUG, 0);
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();
  model_executor.AddGraphNode(0, nullptr);

  uint32_t graph_num = 5;
  for (uint32_t i = 1; i < graph_num; i++) {
    GraphId graph_id = i;
    string graph_name = "test_graph" + to_string(graph_id);

    auto compute_graph = MakeShared<ComputeGraph>(graph_name);
    GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
    EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
    ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());

    GeModelPtr ge_model = MakeShared<GeModel>();
    ge_model->SetGraph(compute_graph);
    ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

    GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
    graph_node->SetGeRootModel(ge_root_model);
    graph_node->SetLoadFlag(true);
    graph_node->SetAsync(false);

    uint32_t event_num_dev_avail = 0;
    switch (graph_id) {
      case 1: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        break;
      }
      case 2: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);

        (void)aclrtGetEventAvailNum(&event_num_dev_avail);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, event_num_dev_avail + 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        break;
      }
      case 3: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        break;
      }
      case 4: {
        shared_ptr<OpDesc> op_desc = std::make_shared<OpDesc>("add", "add");
        AttrUtils::SetBool(op_desc, ATTR_NAME_IS_BLOCKING_OP, true);
        compute_graph->AddNode(op_desc);
        AttrUtils::SetListStr(op_desc, "_hccl_group_id_list", {"group0", "group1"});
        EXPECT_EQ(HcomTopoInfo::Instance().SetGroupOrderedStream(0, "group0", (void *)1), GRAPH_SUCCESS);
        EXPECT_EQ(HcomTopoInfo::Instance().SetGroupOrderedStream(0, "group1", (void *)2), GRAPH_SUCCESS);

        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);

        (void)aclrtGetEventAvailNum(&event_num_dev_avail);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM,
                                      event_num_dev_avail - 2));  // 释放1个，kfc占用2个event， block占用1个event
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
      }
      default:
        break;
    }
  }

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  HcomTopoInfo::Instance().UnsetGroupOrderedStream(0, "group0");
  HcomTopoInfo::Instance().UnsetGroupOrderedStream(0, "group1");
  dlog_setlevel(GE_MODULE_NAME, DLOG_ERROR, 0);
}

TEST_F(UtestModelExecutorTest, test_check_and_release_event_failed) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();
  model_executor.AddGraphNode(0, nullptr);

  uint32_t graph_num = 4;
  for (uint32_t i = 1; i < graph_num; i++) {
    GraphId graph_id = i;
    string graph_name = "test_graph" + to_string(graph_id);

    auto compute_graph = MakeShared<ComputeGraph>(graph_name);
    GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
    EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
    ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());

    GeModelPtr ge_model = MakeShared<GeModel>();
    ge_model->SetGraph(compute_graph);
    ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

    GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
    graph_node->SetGeRootModel(ge_root_model);
    graph_node->SetLoadFlag(true);
    graph_node->SetAsync(false);

    uint32_t event_num_dev_avail = 0;
    switch (graph_id) {
      case 1: {
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, 1));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
        break;
      }
      case 2: {
        shared_ptr<OpDesc> op_desc = std::make_shared<OpDesc>("add", "add");
        AttrUtils::SetBool(op_desc, ATTR_NAME_IS_BLOCKING_OP, true);
        compute_graph->AddNode(op_desc);
        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);

        (void)aclrtGetEventAvailNum(&event_num_dev_avail);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, event_num_dev_avail + 32));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), FAILED);
        break;
      }
      case 3: {
        shared_ptr<OpDesc> op_desc = std::make_shared<OpDesc>("add", "add");
        AttrUtils::SetBool(op_desc, ATTR_NAME_IS_BLOCKING_OP, false);
        compute_graph->AddNode(op_desc);

        shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
        ge_model->SetModelTaskDef(model_task_def);

        (void)aclrtGetEventAvailNum(&event_num_dev_avail);
        EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_EVENT_NUM, event_num_dev_avail + 32));
        EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), FAILED);
        break;
      }
      default:
        break;
    }
  }

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_release_model_check_hccl_task) {
  {
    auto listener = MakeShared<RunAsyncListener>();
    shared_ptr<DavinciModel> davinci_model = MakeShared<DavinciModel>(1, listener);
    davinci_model->SetId(1);
    davinci_model->has_hccl_task_ = true;
    ModelManager::GetInstance().InsertModel(1, davinci_model);
  }

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  string graph_name = "test_graph";
  auto compute_graph = MakeShared<ComputeGraph>(graph_name);

  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);
  ge_root_model->SetModelId(1);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(1);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  graph_node->SetAsync(false);

  EXPECT_EQ(model_executor.ReleaseModel(ge_root_model, graph_node), false);

  ModelManager::GetInstance().GetModel(1)->has_hccl_task_ = false;
  EXPECT_EQ(model_executor.ReleaseModel(ge_root_model, graph_node), true);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_unload_model_check_hccl_task) {
  {
    auto listener = MakeShared<RunAsyncListener>();
    shared_ptr<DavinciModel> davinci_model = MakeShared<DavinciModel>(1, listener);
    davinci_model->SetId(1);
    davinci_model->has_hccl_task_ = true;
    ModelManager::GetInstance().InsertModel(1, davinci_model);
  }

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  string graph_name = "test_graph";
  auto compute_graph = MakeShared<ComputeGraph>(graph_name);
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  ge_root_model->SetModelId(1);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(1);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  graph_node->SetAsync(false);

  EXPECT_EQ(model_executor.ReleaseMemory(ge_root_model, graph_node), false);

  ModelManager::GetInstance().GetModel(1)->has_hccl_task_ = false;
  EXPECT_EQ(model_executor.UnloadPneModel(1, 0, 1), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_check_and_release_memory) {
  {
    auto listener = MakeShared<RunAsyncListener>();
    shared_ptr<DavinciModel> davinci_model1 = MakeShared<DavinciModel>(1, listener);
    davinci_model1->SetId(1);
    davinci_model1->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(1, davinci_model1);
    shared_ptr<DavinciModel> davinci_model2 = MakeShared<DavinciModel>(2, listener);
    davinci_model2->SetId(2);
    davinci_model2->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(2, davinci_model2);
  }

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GeModelPtr ge_model = std::make_shared<GeModel>();
  int64_t memory_size = 25 * 1024UL * 1024UL * 1024UL;
  int64_t weight_size = 25 * 1024UL * 1024UL * 1024UL;
  uint64_t session_id = 0;
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, memory_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, MODEL_ATTR_SESSION_ID, session_id));

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<GraphNode>(graph_id);
  model_executor.AddGraphNode(graph_id, graph_node);

  ComputeGraphPtr compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);
  ge_root_model->SetModelId(2);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  ge_model->model_id_to_session_id_map_[1] = session_id;
  ge_model->model_id_to_session_id_map_[2] = session_id;

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  EXPECT_EQ(model_executor.CheckAndReleaseMemory(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);

  (void)ModelManager::GetInstance().DeleteModel(1U);
  (void)ModelManager::GetInstance().DeleteModel(2U);
}

TEST_F(UtestModelExecutorTest, test_check_and_release_memory_with_refreshable_fm) {
  {
    auto listener = MakeShared<RunAsyncListener>();
    shared_ptr<DavinciModel> davinci_model1 = MakeShared<DavinciModel>(1, listener);
    davinci_model1->SetId(1);
    davinci_model1->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(1, davinci_model1);
    shared_ptr<DavinciModel> davinci_model2 = MakeShared<DavinciModel>(2, listener);
    davinci_model2->SetId(2);
    davinci_model2->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(2, davinci_model2);
  }

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GeModelPtr ge_model = std::make_shared<GeModel>();
  int64_t memory_size = 25 * 1024UL * 1024UL * 1024UL;
  int64_t weight_size = 25 * 1024UL * 1024UL * 1024UL;
  uint64_t session_id = 0;
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, memory_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, MODEL_ATTR_SESSION_ID, session_id));

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<GraphNode>(graph_id);
  model_executor.AddGraphNode(graph_id, graph_node);

  ComputeGraphPtr compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);
  ge_root_model->SetModelId(2);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  auto memory = malloc(10);
  graph_node->SetRefreshableFeatureMemoryBase(memory, 10);

  ge_model->model_id_to_session_id_map_[1] = session_id;
  ge_model->model_id_to_session_id_map_[2] = session_id;

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  EXPECT_EQ(model_executor.CheckAndReleaseMemory(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);

  (void)ModelManager::GetInstance().DeleteModel(1U);
  (void)ModelManager::GetInstance().DeleteModel(2U);
  free(memory);
}

TEST_F(UtestModelExecutorTest, test_check_and_release_memory_with_fix_fm) {
  {
    auto listener = MakeShared<RunAsyncListener>();
    shared_ptr<DavinciModel> davinci_model1 = MakeShared<DavinciModel>(1, listener);
    davinci_model1->SetId(1);
    davinci_model1->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(1, davinci_model1);
    shared_ptr<DavinciModel> davinci_model2 = MakeShared<DavinciModel>(2, listener);
    davinci_model2->SetId(2);
    davinci_model2->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(2, davinci_model2);
  }

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GeModelPtr ge_model = std::make_shared<GeModel>();
  int64_t memory_size = 25 * 1024UL * 1024UL * 1024UL;
  int64_t weight_size = 25 * 1024UL * 1024UL * 1024UL;
  uint64_t session_id = 0;
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, memory_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, MODEL_ATTR_SESSION_ID, session_id));

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<GraphNode>(graph_id);
  model_executor.AddGraphNode(graph_id, graph_node);

  ComputeGraphPtr compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);
  ge_root_model->SetModelId(2);
  auto memory = malloc(10);
  ge_root_model->MutableFixedFeatureMemory().insert(
      {RT_MEMORY_HBM, {RT_MEMORY_HBM, memory, 10, true, false, false, 0U, nullptr}});
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  ge_model->model_id_to_session_id_map_[1] = session_id;
  ge_model->model_id_to_session_id_map_[2] = session_id;

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  EXPECT_EQ(model_executor.CheckAndReleaseMemory(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);

  (void)ModelManager::GetInstance().DeleteModel(1U);
  (void)ModelManager::GetInstance().DeleteModel(2U);
  free(memory);
}

TEST_F(UtestModelExecutorTest, test_flow_model_check_and_release_memory) {
  {
    auto listener = MakeShared<RunAsyncListener>();
    shared_ptr<DavinciModel> davinci_model1 = MakeShared<DavinciModel>(1, listener);
    davinci_model1->SetId(1);
    davinci_model1->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(1, davinci_model1);
    shared_ptr<DavinciModel> davinci_model2 = MakeShared<DavinciModel>(2, listener);
    davinci_model2->SetId(2);
    davinci_model2->is_async_mode_ = true;
    ModelManager::GetInstance().InsertModel(2, davinci_model2);
  }

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GeModelPtr ge_model = std::make_shared<GeModel>();
  int64_t memory_size = 25 * 1024UL * 1024UL * 1024UL;
  int64_t weight_size = 25 * 1024UL * 1024UL * 1024UL;
  uint64_t session_id = 0;
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, memory_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, MODEL_ATTR_SESSION_ID, session_id));

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<GraphNode>(graph_id);
  model_executor.AddGraphNode(graph_id, graph_node);

  ComputeGraphPtr compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);
  ge_root_model->SetModelId(2);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  ge_model->model_id_to_session_id_map_[1] = session_id;
  ge_model->model_id_to_session_id_map_[2] = session_id;

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  EXPECT_EQ(model_executor.CheckAndReleaseMemory(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);

  (void)ModelManager::GetInstance().DeleteModel(1U);
  (void)ModelManager::GetInstance().DeleteModel(2U);
}

TEST_F(UtestModelExecutorTest, test_check_and_release_memory_extend_size_static_memory) {
  {
    auto listener = MakeShared<RunAsyncListener>();
    shared_ptr<DavinciModel> davinci_model1 = MakeShared<DavinciModel>(1, listener);
    davinci_model1->SetId(1);
    ModelManager::GetInstance().InsertModel(1, davinci_model1);
    shared_ptr<DavinciModel> davinci_model2 = MakeShared<DavinciModel>(2, listener);
    davinci_model1->SetId(2);
    ModelManager::GetInstance().InsertModel(2, davinci_model2);
  }

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GeModelPtr ge_model = std::make_shared<GeModel>();
  int64_t memory_size = 2 * 1024UL;
  int64_t weight_size = 2 * 1024UL;
  int64_t zero_copy_memory_size = 1 * 1024UL;
  uint64_t session_id = 0;
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_MEMORY_SIZE, memory_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_WEIGHT_SIZE, weight_size));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, MODEL_ATTR_SESSION_ID, session_id));
  EXPECT_TRUE(AttrUtils::SetInt(ge_model, ATTR_MODEL_ZERO_COPY_MEMORY_SIZE, zero_copy_memory_size));

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<GraphNode>(graph_id);
  model_executor.AddGraphNode(graph_id, graph_node);

  ComputeGraphPtr compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);
  ge_root_model->SetModelId(2);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  // set extend size static memory option
  std::map<std::string, std::string> graph_options;
  graph_options[STATIC_MEMORY_POLICY] = "2";
  graph_options[OPTION_EXEC_REUSE_ZERO_COPY_MEMORY] = "1";
  GetThreadLocalContext().SetGraphOption(graph_options);

  int64_t sum_size = 0;
  bool is_resuse = false;
  // static memory is not malloced, cannot reuse static memory
  EXPECT_EQ(model_executor.GetMemorySizeAfterReuse({ge_model}, graph_node, sum_size, is_resuse), SUCCESS);
  EXPECT_EQ(sum_size, memory_size - zero_copy_memory_size + weight_size);
  EXPECT_FALSE(is_resuse);

  // malloc static memory, reuse static memory
  auto mem_instance = SessionMemAllocator<ActiveMemoryAllocator>::Instance().GetMemAllocator(0, 0);
  LogicalMemorys logical_memorys;
  logical_memorys.emplace_back(0, memory_size);
  std::vector<std::pair<uint8_t *, size_t>> mem_size;
  (void)mem_instance->MallocMemory("", logical_memorys, mem_size, 0);
  EXPECT_EQ(model_executor.GetMemorySizeAfterReuse({ge_model}, graph_node, sum_size, is_resuse), SUCCESS);
  EXPECT_EQ(sum_size, weight_size);
  EXPECT_TRUE(is_resuse);

  EXPECT_EQ(model_executor.CheckAndReleaseMemory(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);

  (void)mem_instance->FreeMemory(0);
  EXPECT_EQ(ModelManager::GetInstance().DeleteModel(1U), SUCCESS);
  EXPECT_EQ(ModelManager::GetInstance().DeleteModel(2U), SUCCESS);
  graph_options[STATIC_MEMORY_POLICY] = "";
  graph_options[OPTION_EXEC_REUSE_ZERO_COPY_MEMORY] = "";
  GetThreadLocalContext().SetGraphOption(graph_options);
}

TEST_F(UtestModelExecutorTest, test_run_thread) {
  std::map<std::string, std::string> graph_options;
  graph_options[STATIC_MEMORY_POLICY] = "4";
  GetThreadLocalContext().SetGraphOption(graph_options);
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GraphId graph_id = 1;
  uint64_t session_id = 0;
  error_message::ErrorManagerContext error_context;
  GEThreadLocalContext context = GetThreadLocalContext();
  const auto callback = [](Status status, std::vector<gert::Tensor> &outputs) {};

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(false);
  graph_node->SetAsync(false);
  graph_node->IncreaseLoadCount();
  graph_node->Lock();

  std::vector<gert::Tensor> input_tensors(1);

  std::shared_ptr<RunArgs> run_args;
  run_args = std::make_shared<RunArgs>();
  ASSERT_TRUE(run_args != nullptr);
  run_args->graph_node = graph_node;
  run_args->graph_id = graph_id;
  run_args->session_id = session_id;
  run_args->error_context = error_context;
  run_args->input_tensor = std::move(input_tensors);
  run_args->context = context;
  run_args->callback = callback;
  EXPECT_EQ(model_executor.PushRunArgs(run_args), SUCCESS);

  while (model_executor.run_args_q_.Size() > 0) {
    usleep(10);  // 0.01ms, Wait for RunThread.
  }
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  EXPECT_EQ(ModelManager::GetInstance().DeleteModel(ge_root_model->GetModelId()), SUCCESS);
  graph_options[STATIC_MEMORY_POLICY] = "";
  GetThreadLocalContext().SetGraphOption(graph_options);
}

TEST_F(UtestModelExecutorTest, test_run_thread_2) {
  GraphId graph_id = 1;
  uint64_t session_id = 0;
  error_message::ErrorManagerContext error_context;
  GEThreadLocalContext context;

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(false);
  graph_node->SetAsync(true);
  graph_node->IncreaseLoadCount();

  std::vector<gert::Tensor> input_tensors(1);

  std::shared_ptr<RunArgs> run_args;
  run_args = std::make_shared<RunArgs>();
  ASSERT_TRUE(run_args != nullptr);
  run_args->graph_node = graph_node;
  run_args->graph_id = graph_id;
  run_args->session_id = session_id;
  run_args->error_context = error_context;
  run_args->input_tensor = std::move(input_tensors);
  run_args->context = context;

  {
    ModelExecutor model_executor;
    EXPECT_EQ(model_executor.Initialize({}, session_id), SUCCESS);
    // Callback for execute.
    std::mutex run_mutex;
    std::condition_variable model_run_cv;
    Status run_status = FAILED;
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      std::unique_lock<std::mutex> lock(run_mutex);
      run_status = status;
      model_run_cv.notify_one();
    };
    run_args->callback = callback;
    graph_node->Lock();
    EXPECT_EQ(model_executor.PushRunArgs(run_args), SUCCESS);
    model_executor.StartRunThread();
    std::unique_lock<std::mutex> lock(run_mutex);
    EXPECT_EQ(model_run_cv.wait_for(lock, std::chrono::seconds(10)), std::cv_status::no_timeout);
    EXPECT_EQ(run_status, SUCCESS);
    EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  }

  {
    graph_node->SetGeRootModel(nullptr);
    ModelExecutor model_executor;
    EXPECT_EQ(model_executor.Initialize({}, session_id), SUCCESS);
    // Callback for execute.
    std::condition_variable model_run_cv;
    Status run_status = FAILED;
    bool call_flag = false;
    size_t sleep_time_max = 5U;
    size_t sleep_time = 0U;
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      run_status = status;
      model_run_cv.notify_one();
      call_flag = true;
    };
    run_args->callback = callback;
    graph_node->Lock();
    EXPECT_EQ(model_executor.PushRunArgs(run_args), SUCCESS);
    model_executor.StartRunThread();
    while (!call_flag) {
      sleep(1);
      if (++sleep_time >= sleep_time_max) {
        break;
      }
    }
    EXPECT_EQ(run_status, PARAM_INVALID);
    EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  }

  graph_node->SetGeRootModel(ge_root_model);
  {
    ModelExecutor model_executor;
    EXPECT_EQ(model_executor.Initialize({}, session_id), SUCCESS);
    // Callback for execute.
    std::mutex run_mutex;
    std::condition_variable model_run_cv;
    Status run_status = FAILED;
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      std::unique_lock<std::mutex> lock(run_mutex);
      run_status = status;
      model_run_cv.notify_one();
    };
    run_args->callback = callback;
    graph_node->SetLoadFlag(false);
    graph_node->SetLoadCount(0);
    graph_node->SetLoadRecord(0);
    graph_node->Lock();
    ModelManager::GetInstance().DeleteModel(ge_root_model->GetModelId());
    EXPECT_EQ(model_executor.PushRunArgs(run_args), SUCCESS);
    model_executor.StartRunThread();
    std::unique_lock<std::mutex> lock(run_mutex);
    EXPECT_EQ(model_run_cv.wait_for(lock, std::chrono::seconds(10)), std::cv_status::no_timeout);
    EXPECT_NE(run_status, SUCCESS);
    EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  }
  ModelManager::GetInstance().DeleteModel(ge_root_model->GetModelId());
}

TEST_F(UtestModelExecutorTest, test_run_thread_3) {
  GraphId graph_id = 1;
  uint64_t session_id = 0;
  error_message::ErrorManagerContext error_context;
  GEThreadLocalContext context;

  auto compute_graph = CreateGraphWithConstOutput();
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(false);
  graph_node->SetAsync(true);
  graph_node->SetLoadCount(0);
  graph_node->SetLoadRecord(0);

  std::vector<gert::Tensor> input_tensors(1);

  std::shared_ptr<RunArgs> run_args;
  run_args = std::make_shared<RunArgs>();
  ASSERT_TRUE(run_args != nullptr);
  run_args->graph_node = graph_node;
  run_args->graph_id = graph_id;
  run_args->session_id = session_id;
  run_args->error_context = error_context;
  run_args->input_tensor = std::move(input_tensors);
  run_args->context = context;

  {
    ModelExecutor model_executor;
    EXPECT_EQ(model_executor.Initialize({}, session_id), SUCCESS);
    // Callback for execute.
    std::mutex run_mutex;
    std::condition_variable model_run_cv;
    Status run_status = FAILED;
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      std::unique_lock<std::mutex> lock(run_mutex);
      run_status = status;
      model_run_cv.notify_one();
    };
    run_args->callback = callback;
    graph_node->Lock();
    auto hybrid_model_ptr = ge::hybrid::HybridDavinciModel::Create(ge_root_model);
    auto shared_model = std::shared_ptr<hybrid::HybridDavinciModel>(hybrid_model_ptr.release());
    ModelManager::GetInstance().InsertModel(ge_root_model->GetModelId(), shared_model);
    shared_model->SetModelId(1);
    shared_model->Init();
    EXPECT_EQ(model_executor.PushRunArgs(run_args), SUCCESS);
    model_executor.StartRunThread();
    std::unique_lock<std::mutex> lock(run_mutex);
    EXPECT_EQ(model_run_cv.wait_for(lock, std::chrono::seconds(10)), std::cv_status::no_timeout);
    EXPECT_NE(run_status, SUCCESS);
    EXPECT_EQ(ModelManager::GetInstance().DeleteModel(ge_root_model->GetModelId()), SUCCESS);
    EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  }
}

TEST_F(UtestModelExecutorTest, test_run_thread_4) {
  GraphId graph_id = 1;
  uint64_t session_id = 0;
  error_message::ErrorManagerContext error_context;
  GEThreadLocalContext context;

  auto compute_graph = CreateGraphWithConstOutput();
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(false);
  graph_node->SetAsync(true);
  graph_node->SetLoadCount(0);
  graph_node->SetLoadRecord(0);

  std::vector<gert::Tensor> input_tensors(1);

  std::shared_ptr<RunArgs> run_args;
  run_args = std::make_shared<RunArgs>();
  ASSERT_TRUE(run_args != nullptr);
  run_args->graph_node = graph_node;
  run_args->graph_id = graph_id;
  run_args->session_id = session_id;
  run_args->error_context = error_context;
  run_args->input_tensor = std::move(input_tensors);
  run_args->context = context;

  {
    ModelExecutor model_executor;
    EXPECT_EQ(model_executor.Initialize({}, session_id), SUCCESS);
    // Callback for execute.
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {};
    run_args->callback = callback;
    graph_node->Lock();
    auto hybrid_model_ptr = ge::hybrid::HybridDavinciModel::Create(ge_root_model);
    auto shared_model = std::shared_ptr<hybrid::HybridDavinciModel>(hybrid_model_ptr.release());
    ModelManager::GetInstance().InsertModel(ge_root_model->GetModelId(), shared_model);
    shared_model->SetModelId(1);
    shared_model->Init();
    shared_ptr<RunAsyncListener> listerner_ptr = MakeShared<RunAsyncListener>();
    shared_model->SetListener(listerner_ptr);
    EXPECT_EQ(model_executor.PushRunArgs(run_args), SUCCESS);
    model_executor.StartRunThread();
    sleep(1);  // wait for thread
    ASSERT_NE(listerner_ptr->sem_.Size() + listerner_ptr->sem_v2_.Size(), 0);
    EXPECT_EQ(ModelManager::GetInstance().DeleteModel(ge_root_model->GetModelId()), SUCCESS);
    EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  }
}

static void test_run_graph(ModelExecutor &model_executor) {
  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());
  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(false);
  graph_node->SetAsync(false);  // RunGraph is Synchronization.
  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);

  std::vector<gert::Tensor> inputs;
  std::vector<gert::Tensor> outputs;
  EXPECT_EQ(model_executor.RunGraph(graph_node, graph_id, inputs, outputs), SUCCESS);
  EXPECT_EQ(ModelManager::GetInstance().DeleteModel(ge_root_model->GetModelId()), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_run_graph_train) {
  GetThreadLocalContext().SetGlobalOption({{OPTION_GRAPH_RUN_MODE, "1"}});
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();
  test_run_graph(model_executor);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_run_graph_infer) {
  GetThreadLocalContext().SetGlobalOption({});
  GetThreadLocalContext().SetSessionOption({});
  GetThreadLocalContext().SetGraphOption({});
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();
  test_run_graph(model_executor);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorTest, test_run_graph_with_stream) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GraphId graph_id = 1;
  auto compute_graph = CreateGraphWithConstOutput();
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetComputeGraph(compute_graph);
  graph_node->SetLoadFlag(false);
  graph_node->SetAsync(true);

  GeTensor tensor;
  std::vector<GeTensor> inputs{tensor};
  std::vector<GeTensor> outputs;

  rtStream_t stream = nullptr;
  aclrtCreateStreamWithConfig(&stream, 0, 0);
  EXPECT_EQ(model_executor.RunGraphWithStream(graph_node, graph_id, stream, inputs, outputs), 1343225857);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);

  aclrtDestroyStream(stream);
}

TEST_F(UtestModelExecutorTest, test_execute_graph_with_stream) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  GraphId graph_id = 1;
  auto compute_graph = CreateGraphWithConstOutput();
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);

  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetComputeGraph(compute_graph);
  graph_node->SetLoadFlag(false);
  graph_node->SetAsync(true);

  std::vector<gert::Tensor> gert_inputs;
  gert_inputs.resize(1);
  std::vector<int32_t> input_data_1(1 * 2 * 3 * 4, 0);
  gert_inputs[0] = {{{1, 2, 3, 4}, {1, 2, 3, 4}},                // shape
                    {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                    gert::kOnDeviceHbm,                          // placement
                    ge::DT_INT32,                                // data type
                    (void *)input_data_1.data()};
  std::vector<gert::Tensor> gert_outputs;

  rtStream_t stream = nullptr;
  aclrtCreateStreamWithConfig(&stream, 0, 0);
  GeTensor tensor;
  std::vector<GeTensor> inputs{tensor};
  std::vector<GeTensor> outputs;
  EXPECT_EQ(model_executor.RunGraphWithStream(graph_node, graph_id, stream, inputs, outputs), PARAM_INVALID);
  EXPECT_EQ(model_executor.ExecuteGraphWithStream(graph_node, graph_id, stream, gert_inputs, gert_outputs),
            ACL_ERROR_GE_EXEC_MODEL_ID_INVALID);
  GraphNodePtr graph_node_2 = MakeShared<ge::GraphNode>(2);
  EXPECT_NE(model_executor.ExecuteGraphWithStream(graph_node_2, 2, stream, gert_inputs, gert_outputs), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  aclrtDestroyStream(stream);
}

static bool is_err_cb_called = false;
static void err_cb_stub(Status sta, std::vector<gert::Tensor> &tens) {
  is_err_cb_called = true;
}

TEST_F(UtestModelExecutorTest, ReturnError) {
  RunAsyncCallbackV2 callback = err_cb_stub;
  Status ret = 0;
  string log_info = string("err log info");

  ModelExecutor model_executor;
  model_executor.ReturnError(callback, ret, log_info);
  EXPECT_TRUE(is_err_cb_called);
}

TEST_F(UtestModelExecutorTest, UpdateFeatureMemoryBase_UpdateOk) {
  auto listener = MakeShared<RunAsyncListener>();
  shared_ptr<DavinciModel> davinci_model = MakeShared<DavinciModel>(1, listener);
  davinci_model->SetId(1);
  davinci_model->is_async_mode_ = true;
  davinci_model->runtime_param_.fm_memory_infos.resize(1U);
  davinci_model->runtime_param_.fm_memory_infos[0U].memory_size = 4;
  ModelManager::GetInstance().InsertModel(1, davinci_model);

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  GeModelPtr ge_model = std::make_shared<GeModel>();
  shared_ptr<domi::ModelTaskDef> model_task_def = std::make_shared<domi::ModelTaskDef>();
  ge_model->SetModelTaskDef(model_task_def);

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<GraphNode>(graph_id);
  model_executor.AddGraphNode(graph_id, graph_node);

  ComputeGraphPtr compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
  ge_root_model->SetModelId(1);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  EXPECT_EQ(model_executor.UpdateFeatureMemoryBase(graph_node, 0x1234, 4), SUCCESS);
  EXPECT_EQ(davinci_model->mem_base_, 0x1234);
  EXPECT_EQ(reinterpret_cast<uintptr_t>(davinci_model->runtime_param_.fm_memory_infos[0U].memory_base), 0x1234);
  EXPECT_EQ(davinci_model->mem_base_size_, 4);
  (void)ModelManager::GetInstance().DeleteModel(1U);
}

TEST_F(UtestModelExecutorTest, MallocAndFreeFixedFeatureMemoryIfNeed_Success_WhenUserNotSetHbmFixedMem) {
  GraphManager graph_manager;
  GeModelPtr ge_model;
  GraphNodePtr graph_node;
  GeRootModelPtr ge_root_model;
  GraphId graph_id = 1;
  CreateSummaryCompiledModel(graph_node, ge_model, ge_root_model);
  graph_manager.AddGraphNode(graph_id, graph_node);
  graph_node->SetBuildFlag(true);
  graph_node->SetCompiledFlag(true);

  ModelExecutor model_executor;
  model_executor.AddGraphNode(graph_id, graph_node);
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  graph_manager.executor_ = &model_executor;
  CompiledGraphSummaryPtr summary = nullptr;
  EXPECT_EQ(graph_manager.GetCompiledGraphSummary(graph_id, summary), SUCCESS);
  ASSERT_NE(summary, nullptr);

  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());
  EXPECT_EQ(model_executor.MallocFixedFeatureMemoryIfNeed(graph_node, ge_root_model, nullptr), SUCCESS);
  auto all_fixed_feature_mem = ge_root_model->GetFixedFeatureMemory();
  ASSERT_EQ(all_fixed_feature_mem.size(), 2U);

  const auto hbm_iter = all_fixed_feature_mem.find(RT_MEMORY_HBM);
  ASSERT_NE(hbm_iter, all_fixed_feature_mem.end());
  EXPECT_NE(hbm_iter->second.addr, nullptr);
  EXPECT_EQ(hbm_iter->second.block, nullptr);
  EXPECT_EQ(hbm_iter->second.size, 8);
  EXPECT_TRUE(hbm_iter->second.ge_alloc);
  EXPECT_FALSE(hbm_iter->second.user_alloc);

  const auto p2p_iter = all_fixed_feature_mem.find(RT_MEMORY_P2P_DDR);
  ASSERT_NE(p2p_iter, all_fixed_feature_mem.cend());
  EXPECT_NE(p2p_iter->second.addr, nullptr);
  EXPECT_EQ(p2p_iter->second.block, nullptr);
  EXPECT_EQ(p2p_iter->second.size, 1024);
  EXPECT_TRUE(p2p_iter->second.ge_alloc);
  EXPECT_FALSE(p2p_iter->second.user_alloc);

  EXPECT_EQ(model_executor.FreeFixedFeatureMemoryIfNeed(ge_root_model), SUCCESS);
  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());
}

TEST_F(UtestModelExecutorTest, MallocAndFreeFixedFeatureMemoryIfNeed_Success_UseFixedBaseExpandableAllocator) {
  mmSetEnv("GE_USE_STATIC_MEMORY", "4", 1);
  GraphManager graph_manager;
  GeModelPtr ge_model;
  GraphNodePtr graph_node;
  GeRootModelPtr ge_root_model;
  GraphId graph_id = 1;
  CreateSummaryCompiledModel(graph_node, ge_model, ge_root_model);
  graph_manager.AddGraphNode(graph_id, graph_node);
  graph_node->SetBuildFlag(true);
  graph_node->SetCompiledFlag(true);

  ModelExecutor model_executor;
  uint64_t session_id = 12091530;
  model_executor.AddGraphNode(graph_id, graph_node);
  EXPECT_EQ(model_executor.Initialize({}, session_id), SUCCESS);

  graph_manager.executor_ = &model_executor;
  CompiledGraphSummaryPtr summary = nullptr;
  EXPECT_EQ(graph_manager.GetCompiledGraphSummary(graph_id, summary), SUCCESS);
  ASSERT_NE(summary, nullptr);

  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());

  EXPECT_EQ(model_executor.MallocFixedFeatureMemoryIfNeed(graph_node, ge_root_model, nullptr), SUCCESS);
  auto all_fixed_feature_mem = ge_root_model->GetFixedFeatureMemory();
  ASSERT_EQ(all_fixed_feature_mem.size(), 2U);

  const auto hbm_iter = all_fixed_feature_mem.find(RT_MEMORY_HBM);
  ASSERT_NE(hbm_iter, all_fixed_feature_mem.end());
  EXPECT_NE(hbm_iter->second.addr, nullptr);
  EXPECT_NE(hbm_iter->second.block, nullptr);
  EXPECT_EQ(hbm_iter->second.size, 8);
  EXPECT_TRUE(hbm_iter->second.ge_alloc);
  EXPECT_FALSE(hbm_iter->second.user_alloc);

  const auto p2p_iter = all_fixed_feature_mem.find(RT_MEMORY_P2P_DDR);
  ASSERT_NE(p2p_iter, all_fixed_feature_mem.cend());
  EXPECT_NE(p2p_iter->second.addr, nullptr);
  EXPECT_NE(p2p_iter->second.block, nullptr);
  EXPECT_EQ(p2p_iter->second.size, 1024);
  EXPECT_TRUE(p2p_iter->second.ge_alloc);
  EXPECT_FALSE(p2p_iter->second.user_alloc);

  auto hbm_session_allocator = SessionMemAllocator<FixedBaseExpandableAllocator>::Instance().GetMemAllocator(
      session_id, GetContext().DeviceId(), RT_MEMORY_HBM);
  auto p2p_session_allocator = SessionMemAllocator<FixedBaseExpandableAllocator>::Instance().GetMemAllocator(
      session_id, GetContext().DeviceId(), RT_MEMORY_P2P_DDR);

  auto hbm_mem_block = hbm_session_allocator->Malloc(2048);
  ASSERT_NE(hbm_mem_block, nullptr);
  auto p2p_mem_block = p2p_session_allocator->Malloc(2048);
  ASSERT_NE(p2p_mem_block, nullptr);

  ASSERT_EQ(hbm_mem_block->GetAddr(), hbm_iter->second.addr);
  ASSERT_EQ(p2p_mem_block->GetAddr(), p2p_iter->second.addr);

  hbm_mem_block->Free();
  p2p_mem_block->Free();

  EXPECT_EQ(model_executor.FreeFixedFeatureMemoryIfNeed(ge_root_model), SUCCESS);
  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());
  mmSetEnv("GE_USE_STATIC_MEMORY", "0", 1);
}

TEST_F(UtestModelExecutorTest, FreeFixedFeatureMemory_WhenLoadFailed) {
  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  model_executor.StartRunThread();

  Graph graph("test_graph");
  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  compute_graph->SetGraphUnknownFlag(true);
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GraphId graph_id = 1;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);
  graph_node->SetLoadFlag(true);
  graph_node->SetAsync(true);

  const std::string purpose = MemTypeUtils::ToString(RT_MEMORY_HBM) + " fixed feature base";
  auto &mem_instance = MemManager::Instance().MemInstance(RT_MEMORY_HBM);
  auto addr = mem_instance.MallocMemory(purpose, 8 * 1024 * 1024, GetContext().DeviceId());
  ASSERT_NE(addr, nullptr);
  (void)ge_root_model->MutableFixedFeatureMemory().insert(
      {RT_MEMORY_HBM, {RT_MEMORY_HBM, addr, 8 * 1024 * 1024, false, true, false, 0, nullptr}});

  // GeModel is null, DavinciModel::Assign will return FAILED
  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), PARAM_INVALID);  // GeModel is null

  // 加载失败后，这里的内存被释放
  EXPECT_TRUE(ge_root_model->MutableFixedFeatureMemory().empty());
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
  unsetenv(kEnvGeuseStaticMemory.c_str());
}

TEST_F(UtestModelExecutorTest, MallocAndFreeFixedFeatureMemoryIfNeed_Success_WhenUserSetHbmFixedMem) {
  GraphManager graph_manager;
  GeModelPtr ge_model;
  GraphNodePtr graph_node;
  GeRootModelPtr ge_root_model;
  GraphId graph_id = 1;
  CreateSummaryCompiledModel(graph_node, ge_model, ge_root_model);
  graph_manager.AddGraphNode(graph_id, graph_node);
  graph_node->SetBuildFlag(true);
  graph_node->SetCompiledFlag(true);

  ModelExecutor model_executor;
  model_executor.AddGraphNode(graph_id, graph_node);
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  graph_manager.executor_ = &model_executor;
  CompiledGraphSummaryPtr summary = nullptr;
  EXPECT_EQ(graph_manager.GetCompiledGraphSummary(graph_id, summary), SUCCESS);
  ASSERT_NE(summary, nullptr);

  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());
  graph_manager.SetFixedFeatureMemoryBase(graph_id, MemoryType::MEMORY_TYPE_DEFAULT, (void *)0x1234, 12U);
  EXPECT_EQ(ge_root_model->GetFixedFeatureMemory().size(), 1U);

  EXPECT_EQ(model_executor.MallocFixedFeatureMemoryIfNeed(graph_node, ge_root_model, nullptr), SUCCESS);
  auto all_fixed_feature_mem = ge_root_model->GetFixedFeatureMemory();
  ASSERT_EQ(all_fixed_feature_mem.size(), 2U);

  const auto hbm_iter = all_fixed_feature_mem.find(RT_MEMORY_HBM);
  ASSERT_NE(hbm_iter, all_fixed_feature_mem.end());
  EXPECT_NE(hbm_iter->second.addr, nullptr);
  EXPECT_EQ(hbm_iter->second.block, nullptr);
  EXPECT_EQ(hbm_iter->second.size, 12);
  EXPECT_FALSE(hbm_iter->second.ge_alloc);  // ge_alloc is false
  EXPECT_TRUE(hbm_iter->second.user_alloc);

  const auto p2p_iter = all_fixed_feature_mem.find(RT_MEMORY_P2P_DDR);
  ASSERT_NE(p2p_iter, all_fixed_feature_mem.cend());
  EXPECT_NE(p2p_iter->second.addr, nullptr);
  EXPECT_EQ(p2p_iter->second.block, nullptr);
  EXPECT_EQ(p2p_iter->second.size, 1024);
  EXPECT_TRUE(p2p_iter->second.ge_alloc);
  EXPECT_FALSE(p2p_iter->second.user_alloc);

  EXPECT_EQ(model_executor.FreeFixedFeatureMemoryIfNeed(ge_root_model), SUCCESS);
  EXPECT_EQ(ge_root_model->GetFixedFeatureMemory().size(), 1U);
}

TEST_F(UtestModelExecutorTest, MallocAndFreeFixedFeatureMemoryIfNeed_ExternalAllocator_Success) {
  std::shared_ptr<Allocator> external_allocator = MakeShared<ExternalAllocatorUtStub>();
  ExternalAllocatorManager::SetExternalAllocator(rtStream_t(0x1), external_allocator);
  GraphManager graph_manager;
  GeModelPtr ge_model;
  GraphNodePtr graph_node;
  GeRootModelPtr ge_root_model;
  GraphId graph_id = 1;
  CreateSummaryCompiledModel(graph_node, ge_model, ge_root_model);
  graph_manager.AddGraphNode(graph_id, graph_node);
  graph_node->SetBuildFlag(true);
  graph_node->SetCompiledFlag(true);

  ModelExecutor model_executor;
  model_executor.AddGraphNode(graph_id, graph_node);
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  graph_manager.executor_ = &model_executor;
  CompiledGraphSummaryPtr summary = nullptr;
  EXPECT_EQ(graph_manager.GetCompiledGraphSummary(graph_id, summary), SUCCESS);
  ASSERT_NE(summary, nullptr);
  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());

  EXPECT_EQ(model_executor.MallocFixedFeatureMemoryIfNeed(graph_node, ge_root_model, rtStream_t(0x1)), SUCCESS);
  auto all_fixed_feature_mem = ge_root_model->GetFixedFeatureMemory();
  ASSERT_EQ(all_fixed_feature_mem.size(), 2U);

  const auto hbm_iter = all_fixed_feature_mem.find(RT_MEMORY_HBM);
  ASSERT_NE(hbm_iter, all_fixed_feature_mem.end());
  EXPECT_NE(hbm_iter->second.addr, nullptr);
  ASSERT_NE(hbm_iter->second.block, nullptr);  // external allocator, block is not nullptr
  EXPECT_EQ(hbm_iter->second.size, 8);
  EXPECT_TRUE(hbm_iter->second.ge_alloc);
  EXPECT_FALSE(hbm_iter->second.user_alloc);

  const auto p2p_iter = all_fixed_feature_mem.find(RT_MEMORY_P2P_DDR);
  ASSERT_NE(p2p_iter, all_fixed_feature_mem.cend());
  EXPECT_NE(p2p_iter->second.addr, nullptr);
  EXPECT_EQ(p2p_iter->second.block, nullptr);
  EXPECT_EQ(p2p_iter->second.size, 1024);
  EXPECT_TRUE(p2p_iter->second.ge_alloc);
  EXPECT_FALSE(p2p_iter->second.user_alloc);

  EXPECT_EQ(model_executor.FreeFixedFeatureMemoryIfNeed(ge_root_model), SUCCESS);
  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());
  ExternalAllocatorManager::DeleteExternalAllocator(rtStream_t(0x1));
}

TEST_F(UtestModelExecutorTest, MallocAndFreeFixedFeatureMemoryIfNeed_UserHasSetFeatureMemoryBase_NoNeedToMallocFixed) {
  std::shared_ptr<Allocator> external_allocator = MakeShared<ExternalAllocatorUtStub>();
  ExternalAllocatorManager::SetExternalAllocator(rtStream_t(0x1), external_allocator);
  GraphManager graph_manager;
  GeModelPtr ge_model;
  GraphNodePtr graph_node;
  GeRootModelPtr ge_root_model;
  GraphId graph_id = 1;
  CreateSummaryCompiledModel(graph_node, ge_model, ge_root_model);
  graph_manager.AddGraphNode(graph_id, graph_node);
  graph_node->SetBuildFlag(true);
  graph_node->SetCompiledFlag(true);
  void *p = (void *)0x1234;
  EXPECT_EQ(graph_manager.UpdateFeatureMemoryBase(graph_id, p, 1024), SUCCESS);

  ModelExecutor model_executor;
  model_executor.AddGraphNode(graph_id, graph_node);
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  graph_manager.executor_ = &model_executor;
  CompiledGraphSummaryPtr summary = nullptr;
  EXPECT_EQ(graph_manager.GetCompiledGraphSummary(graph_id, summary), SUCCESS);
  ASSERT_NE(summary, nullptr);
  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());

  EXPECT_EQ(model_executor.MallocFixedFeatureMemoryIfNeed(graph_node, ge_root_model, rtStream_t(0x1)), SUCCESS);
  auto all_fixed_feature_mem = ge_root_model->GetFixedFeatureMemory();
  ASSERT_EQ(all_fixed_feature_mem.size(), 1U);

  const auto hbm_iter = all_fixed_feature_mem.find(RT_MEMORY_HBM);
  ASSERT_EQ(hbm_iter, all_fixed_feature_mem.end());

  const auto p2p_iter = all_fixed_feature_mem.find(RT_MEMORY_P2P_DDR);
  ASSERT_NE(p2p_iter, all_fixed_feature_mem.cend());
  EXPECT_NE(p2p_iter->second.addr, nullptr);
  EXPECT_EQ(p2p_iter->second.block, nullptr);
  EXPECT_EQ(p2p_iter->second.size, 1024);
  EXPECT_TRUE(p2p_iter->second.ge_alloc);
  EXPECT_FALSE(p2p_iter->second.user_alloc);

  EXPECT_EQ(model_executor.FreeFixedFeatureMemoryIfNeed(ge_root_model), SUCCESS);
  EXPECT_TRUE(ge_root_model->GetFixedFeatureMemory().empty());
  ExternalAllocatorManager::DeleteExternalAllocator(rtStream_t(0x1));
}

// ============================================================================
// OM2 Online Mode Tests
// ============================================================================

TEST_F(UtestModelExecutorTest, Om2Mode_OptionNotSet_IsFalse) {
  GetThreadLocalContext().SetGraphOption({});
  EXPECT_FALSE(IsOm2OnlineMode());
}

TEST_F(UtestModelExecutorTest, Om2Mode_ModelFormatOm2_IsTrue) {
  GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
  EXPECT_TRUE(IsOm2OnlineMode());
  GetThreadLocalContext().SetGraphOption({});
}

TEST_F(UtestModelExecutorTest, Om2Mode_DynamicSwitch) {
  GetThreadLocalContext().SetGraphOption({});
  EXPECT_FALSE(IsOm2OnlineMode());

  GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM2)}});
  EXPECT_TRUE(IsOm2OnlineMode());

  GetThreadLocalContext().SetGraphOption({});
  EXPECT_FALSE(IsOm2OnlineMode());
}

TEST_F(UtestModelExecutorTest, Om2Mode_ModelFormatOm_IsFalse) {
  GetThreadLocalContext().SetGraphOption({{"ge.modelFormat", std::to_string(MODEL_FORMAT_OM)}});
  EXPECT_FALSE(IsOm2OnlineMode());
  GetThreadLocalContext().SetGraphOption({});
}

TEST_F(UtestModelExecutorTest, RunGraphWithStreamOm2_ConvertsCallerOutputsToGertOutputs) {
  GeTensorDesc desc(GeShape({1, 4}), FORMAT_ND, DT_FLOAT);
  desc.SetPlacement(kPlacementDevice);
  GeTensor output(desc);
  std::vector<uint8_t> data(16U, 0U);
  ASSERT_EQ(output.SetData(data.data(), data.size()), SUCCESS);

  std::vector<GeTensor> ge_outputs{output};
  std::vector<gert::Tensor> gert_outputs;
  ASSERT_EQ(TensorTransUtils::GeTensors2GertTensors(ge_outputs, gert_outputs), SUCCESS);

  ASSERT_EQ(gert_outputs.size(), 1U);
  EXPECT_NE(gert_outputs[0].GetAddr(), nullptr);
  EXPECT_EQ(gert_outputs[0].GetSize(), data.size());
}

TEST_F(UtestModelExecutorTest, DumpDebugJSONPrint_ReturnsUnsupportedInOm2Mode) {
  GraphOptionsGuard guard;
  EnableOm2OnlineMode();
  ModelExecutor model_executor;
  AscendString json_result;
  EXPECT_EQ(model_executor.DumpDebugJSONPrint(1U, 1U, 0U, json_result), GE_GRAPH_UNSUPPORTED);
}

class UtestModelExecutorOm2Test : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    test_work_dir_ = EnvPath().GetOrCreateCaseTmpPath("UtestModelExecutorOm2");
    setenv("ASCEND_WORK_PATH", test_work_dir_.c_str(), 1);

    const std::string src_path = PathUtils::Join({test_work_dir_, "fake_om2.cpp"});
    fake_so_path_ = PathUtils::Join({test_work_dir_, "libfake_om2.so"});
    std::ofstream ofs(src_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(ofs.is_open());
    ofs << MakeFakeOm2SoSource();
    ofs.close();
    const std::string compile_cmd = "ASAN_OPTIONS=detect_leaks=0 LSAN_OPTIONS=detect_leaks=0 g++ -shared -fPIC -o " +
                                    fake_so_path_ + " " + src_path;
    ASSERT_EQ(std::system(compile_cmd.c_str()), 0);
    ASSERT_EQ(mmAccess2(fake_so_path_.c_str(), M_F_OK), EOK);
  }

  static void TearDownTestSuite() {
    unsetenv("ASCEND_WORK_PATH");
    EnvPath().RemoveRfCaseTmpPath("UtestModelExecutorOm2");
  }

  static std::string test_work_dir_;
  static std::string fake_so_path_;
  GraphOptionsGuard graph_options_guard_;
};

std::string UtestModelExecutorOm2Test::test_work_dir_;
std::string UtestModelExecutorOm2Test::fake_so_path_;

TEST_F(UtestModelExecutorOm2Test, RunGraph_HostInput_Success) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 2001;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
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

TEST_F(UtestModelExecutorOm2Test, RunGraph_NotLoaded_ReturnsGraphNotExist) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 3001;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  std::vector<gert::Tensor> inputs(1);
  std::vector<gert::Tensor> outputs(1);
  EXPECT_EQ(model_executor.RunGraph(graph_node, graph_id, inputs, outputs), GE_GRAPH_GRAPH_NOT_EXIST);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorOm2Test, UnloadGraph_NotLoaded_ReturnsSuccess) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 3002;
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorOm2Test, RunGraph_EmptyOutputs_PrepareOm2Outputs) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 3006;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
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

TEST_F(UtestModelExecutorOm2Test, LoadAndUnload_Success) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 3007;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);

  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

// 静态模型（未设置 Unknown 标志）在 OM2 online 模式下允许加载与卸载：host 输入由模型 SO 原生消化
TEST_F(UtestModelExecutorOm2Test, LoadGraph_StaticModel_Success) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("static_graph");
  auto ge_root_model = MakeShared<GeRootModel>();
  ASSERT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 3014U;
  auto graph_node = MakeShared<GraphNode>(graph_id);
  graph_node->SetGeRootModel(ge_root_model);

  auto model_data = MakeShared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_));
  ge_root_model->SetOm2ModelData(model_data);

  EXPECT_EQ(model_executor.LoadGraph(ge_root_model, graph_node), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, graph_id), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorOm2Test, UnloadGraph_StaticModelNotLoaded_ReturnsSuccess) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("static_graph");
  auto ge_root_model = MakeShared<GeRootModel>();
  ASSERT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  EXPECT_EQ(model_executor.UnloadGraph(ge_root_model, 3015U), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

TEST_F(UtestModelExecutorOm2Test, LoadGraph_ExternalConstAndFeatureMemory_Success) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 3011;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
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

TEST_F(UtestModelExecutorOm2Test, UnloadOm2Graph_UnknownGraph_ReturnsSuccess) {
  ModelExecutor model_executor;
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(model_executor.UnloadOm2Graph(ge_root_model, 3012U), SUCCESS);
}

TEST_F(UtestModelExecutorOm2Test, RunGraphWithStream_Om2Mode_Success) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  compute_graph->SetGraphUnknownFlag(true);
  GraphId graph_id = 3013;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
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

TEST_F(UtestModelExecutorOm2Test, PaRemapped_ReturnsUnsupported) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(1U);
  graph_node->SetGeRootModel(MakeShared<GeRootModel>());

  std::vector<std::pair<uint64_t, uint64_t>> cross_ranges;
  EXPECT_EQ(model_executor.PaRemapped(graph_node, 0U, 0U, 0U, cross_ranges), GE_GRAPH_UNSUPPORTED);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

namespace {
class QueuedOm2Runtime final : public AclRuntimeStub {
 public:
  aclError aclrtSetDevice(int32_t) override {
    if (std::this_thread::get_id() == owner_thread_) {
      return ACL_SUCCESS;
    }
    ++set_calls;
    return fail_set ? ACL_ERROR_FAILURE : ACL_SUCCESS;
  }
  aclError aclrtResetDevice(int32_t) override {
    reset_callback_counts.push_back(callback_calls.load());
    return ACL_SUCCESS;
  }
  void ResetTracking() {
    set_calls = 0U;
    callback_calls = 0U;
    reset_callback_counts.clear();
  }
  std::atomic<size_t> set_calls{0U};
  std::atomic<size_t> callback_calls{0U};
  bool fail_set = false;
  std::vector<size_t> reset_callback_counts;

 private:
  const std::thread::id owner_thread_{std::this_thread::get_id()};
};

struct QueuedOm2RuntimeGuard {
  QueuedOm2RuntimeGuard() : saved(AclRuntimeStub::instance_), runtime(std::make_shared<QueuedOm2Runtime>()) {
    AclRuntimeStub::SetInstance(runtime);
  }
  ~QueuedOm2RuntimeGuard() {
    AclRuntimeStub::SetInstance(saved);
  }
  std::shared_ptr<AclRuntimeStub> saved;
  std::shared_ptr<QueuedOm2Runtime> runtime;
};

GraphNodePtr MakeQueuedOm2Node(GraphId id, const std::string &so_path) {
  auto graph = MakeShared<ComputeGraph>("queued_om2");
  graph->SetGraphUnknownFlag(true);
  auto root = MakeShared<GeRootModel>();
  if (root->Initialize(graph) != SUCCESS) {
    return nullptr;
  }
  auto model = MakeShared<GeModel>();
  model->SetGraph(graph);
  root->SetSubgraphInstanceNameToModel(graph->GetName(), model);
  root->SetOm2ModelData(std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(so_path)));
  auto node = MakeShared<GraphNode>(id);
  node->SetGeRootModel(root);
  node->SetLoadCount(1U);
  return node;
}

std::shared_ptr<RunArgs> QueuedOm2Args(const GraphNodePtr &node, const RunAsyncCallbackV2 &callback) {
  auto args = std::make_shared<RunArgs>();
  args->graph_id = node->GetGraphId();
  args->graph_node = node;
  args->context = GetThreadLocalContext();
  args->session_id = 0U;
  args->input_tensor.resize(1U);
  args->callback = callback;
  node->Lock();
  node->SetRunFlag(true);
  return args;
}

struct QueuedOm2MockGuard {
  ~QueuedOm2MockGuard() {
    GlobalMockObject::verify();
    GlobalMockObject::reset();
  }
};

Status QueuedDynamicOutput(gert::Om2ModelExecutor *, void *stream, const std::vector<gert::Tensor> &,
                           std::vector<gert::Tensor> &outputs, gert::Allocators *allocators) {
  EXPECT_EQ(stream, nullptr);
  EXPECT_EQ(allocators, nullptr);
  if (outputs.size() != 1U) {
    return FAILED;
  }
  static float data[6U] = {1, 2, 3, 4, 5, 6};
  outputs[0U].MutableOriginShape() = gert::Shape{2, 3};
  outputs[0U].MutableStorageShape() = gert::Shape{2, 3};
  outputs[0U].SetData(gert::TensorData(data, nullptr, sizeof(data), gert::kOnHost));
  return SUCCESS;
}
}  // namespace

TEST_F(UtestModelExecutorOm2Test, RunThread_Om2Mode_AutoLoadsAndReusesLoadedModel) {
  EnableOm2OnlineMode();
  QueuedOm2RuntimeGuard runtime_guard;
  auto &runtime = *runtime_guard.runtime;
  ModelExecutor executor;
  ASSERT_EQ(executor.Initialize({}, 0U), SUCCESS);
  runtime.ResetTracking();
  auto node = MakeQueuedOm2Node(4001U, fake_so_path_);
  ASSERT_NE(node, nullptr);
  EXPECT_FALSE(node->GetLoadFlag());
  executor.StartRunThread();
  uint32_t loaded_id = INVALID_MODEL_ID;
  for (size_t run = 0U; run < 2U; ++run) {
    std::promise<Status> completion;
    auto finished = completion.get_future();
    const auto callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_FALSE(node->GetRunFlag());
      EXPECT_EQ(outputs.size(), 1U);
      EXPECT_EQ(runtime.reset_callback_counts.size(), run);
      ++runtime.callback_calls;
      completion.set_value(status);
    };
    ASSERT_EQ(executor.PushRunArgs(QueuedOm2Args(node, callback)), SUCCESS);
    const auto wait_status = finished.wait_for(std::chrono::seconds(5));
    if (wait_status != std::future_status::ready) {
      EXPECT_EQ(executor.Finalize(), SUCCESS);
    }
    ASSERT_EQ(wait_status, std::future_status::ready);
    EXPECT_EQ(finished.get(), SUCCESS);
    EXPECT_TRUE(node->GetLoadFlag());
    const auto current_id = node->GetGeRootModel()->GetModelId();
    if (run == 0U) {
      loaded_id = current_id;
      EXPECT_NE(loaded_id, INVALID_MODEL_ID);
    } else {
      EXPECT_EQ(current_id, loaded_id);
    }
  }
  EXPECT_EQ(executor.Finalize(), SUCCESS);
  // LoadOm2Graph also selects the device once during the initial load.
  EXPECT_EQ(runtime.set_calls.load(), 3U);
  EXPECT_EQ(runtime.reset_callback_counts, (std::vector<size_t>{1U, 2U}));
}

TEST_F(UtestModelExecutorOm2Test, RunThread_Om2Mode_DynamicOutputsReachCallback) {
  EnableOm2OnlineMode();
  QueuedOm2RuntimeGuard runtime_guard;
  auto &runtime = *runtime_guard.runtime;
  QueuedOm2MockGuard mocks;
  MOCKER_CPP(&gert::Om2ModelExecutor::IsDynamicModel).stubs().will(returnValue(true));
  MOCKER_CPP(&gert::Om2ModelExecutor::RunDynamicOnline).stubs().will(invoke(QueuedDynamicOutput));
  ModelExecutor executor;
  ASSERT_EQ(executor.Initialize({}, 0U), SUCCESS);
  runtime.ResetTracking();
  auto node = MakeQueuedOm2Node(4002U, fake_so_path_);
  ASSERT_NE(node, nullptr);
  std::promise<Status> completion;
  auto finished = completion.get_future();
  const auto callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_FALSE(node->GetRunFlag());
    EXPECT_TRUE(runtime.reset_callback_counts.empty());
    if (status == SUCCESS && outputs.size() == 1U) {
      EXPECT_EQ(outputs[0U].GetOriginShape(), (gert::Shape{2, 3}));
      EXPECT_EQ(outputs[0U].GetStorageShape(), (gert::Shape{2, 3}));
      EXPECT_EQ(outputs[0U].GetSize(), 6U * sizeof(float));
      EXPECT_NE(outputs[0U].GetAddr(), nullptr);
      if (outputs[0U].GetAddr() != nullptr) {
        EXPECT_EQ(static_cast<const float *>(outputs[0U].GetAddr())[5U], 6.0F);
      }
    } else {
      ADD_FAILURE() << "Dynamic outputs were not returned";
    }
    ++runtime.callback_calls;
    completion.set_value(status);
  };
  ASSERT_EQ(executor.PushRunArgs(QueuedOm2Args(node, callback)), SUCCESS);
  executor.StartRunThread();
  const auto wait_status = finished.wait_for(std::chrono::seconds(5));
  if (wait_status != std::future_status::ready) {
    EXPECT_EQ(executor.Finalize(), SUCCESS);
  }
  ASSERT_EQ(wait_status, std::future_status::ready);
  EXPECT_EQ(finished.get(), SUCCESS);
  EXPECT_EQ(executor.Finalize(), SUCCESS);
  EXPECT_EQ(runtime.reset_callback_counts, (std::vector<size_t>{1U}));
}

TEST_F(UtestModelExecutorOm2Test, RunThread_Om2Mode_FailuresClearRunFlagAndNotifyBeforeReset) {
  EnableOm2OnlineMode();
  for (size_t failure = 0U; failure < 4U; ++failure) {
    SCOPED_TRACE(failure);
    QueuedOm2RuntimeGuard runtime_guard;
    auto &runtime = *runtime_guard.runtime;
    QueuedOm2MockGuard mocks;
    ModelExecutor executor;
    ASSERT_EQ(executor.Initialize({}, 0U), SUCCESS);
    runtime.ResetTracking();
    auto node = MakeQueuedOm2Node(4010U + failure, fake_so_path_);
    ASSERT_NE(node, nullptr);
    if (failure == 0U) {
      runtime.fail_set = true;
    } else if (failure == 1U) {
      node->GetGeRootModel()->SetOm2ModelData(nullptr);
    } else if (failure == 2U) {
      MOCKER_CPP(&ModelExecutor::RunOm2Graph).stubs().will(returnValue(FAILED));
    } else {
      MOCKER_CPP(&ModelExecutor::LoadOm2Graph).stubs().will(returnValue(GE_GRAPH_GRAPH_NOT_EXIST));
    }
    std::promise<Status> completion;
    auto finished = completion.get_future();
    const auto callback = [&](Status status, std::vector<gert::Tensor> &) {
      EXPECT_FALSE(node->GetRunFlag());
      EXPECT_TRUE(runtime.reset_callback_counts.empty());
      ++runtime.callback_calls;
      completion.set_value(status);
    };
    ASSERT_EQ(executor.PushRunArgs(QueuedOm2Args(node, callback)), SUCCESS);
    executor.StartRunThread();
    const auto wait_status = finished.wait_for(std::chrono::seconds(5));
    if (wait_status != std::future_status::ready) {
      EXPECT_EQ(executor.Finalize(), SUCCESS);
    }
    ASSERT_EQ(wait_status, std::future_status::ready);
    const auto status = finished.get();
    EXPECT_NE(status, SUCCESS);
    if (failure == 3U) {
      EXPECT_EQ(status, GE_GRAPH_GRAPH_NOT_EXIST);
    }
    EXPECT_EQ(executor.Finalize(), SUCCESS);
    EXPECT_FALSE(node->GetRunFlag());
    EXPECT_EQ(runtime.set_calls.load(), (failure == 0U || failure == 3U) ? 1U : 2U);
    EXPECT_EQ(runtime.reset_callback_counts, failure == 0U ? std::vector<size_t>{} : std::vector<size_t>{1U});
  }
}

TEST_F(UtestModelExecutorOm2Test, RunThread_Om2Mode_EmptyCallbackStillCompletesAndResetsDevice) {
  EnableOm2OnlineMode();
  QueuedOm2RuntimeGuard runtime_guard;
  auto &runtime = *runtime_guard.runtime;
  ModelExecutor executor;
  ASSERT_EQ(executor.Initialize({}, 0U), SUCCESS);
  runtime.ResetTracking();
  auto node = MakeQueuedOm2Node(4020U, fake_so_path_);
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(executor.PushRunArgs(QueuedOm2Args(node, {})), SUCCESS);
  executor.StartRunThread();
  // Reacquiring the graph lock waits for the first request without a timed sleep.
  std::promise<Status> completion;
  auto finished = completion.get_future();
  const auto callback = [&](Status status, std::vector<gert::Tensor> &) {
    ++runtime.callback_calls;
    completion.set_value(status);
  };
  ASSERT_EQ(executor.PushRunArgs(QueuedOm2Args(node, callback)), SUCCESS);
  const auto wait_status = finished.wait_for(std::chrono::seconds(5));
  if (wait_status != std::future_status::ready) {
    EXPECT_EQ(executor.Finalize(), SUCCESS);
  }
  ASSERT_EQ(wait_status, std::future_status::ready);
  EXPECT_EQ(finished.get(), SUCCESS);
  EXPECT_EQ(executor.Finalize(), SUCCESS);
  EXPECT_FALSE(node->GetRunFlag());
  EXPECT_EQ(runtime.reset_callback_counts, (std::vector<size_t>{0U, 1U}));
}

TEST_F(UtestModelExecutorOm2Test, RunThread_ExternalExecuteGraphAutoLoadsWithoutModelFormat) {
  GetThreadLocalContext().SetGraphOption({});
  QueuedOm2RuntimeGuard runtime_guard;
  auto &runtime = *runtime_guard.runtime;
  ModelExecutor executor;
  ASSERT_EQ(executor.Initialize({}, 0U), SUCCESS);
  runtime.ResetTracking();
  auto root = MakeShared<GeRootModel>();
  auto node = MakeShared<GraphNode>(4030U);
  node->SetGraph(GraphUtilsEx::ExecuteGraph2Graph(std::make_shared<ExecuteGraph>("queued_execute")));
  node->SetGeRootModel(root);
  node->SetLoadCount(1U);
  root->SetOm2ModelData(std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_)));
  std::promise<Status> completion;
  auto finished = completion.get_future();
  const auto callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_FALSE(node->GetRunFlag());
    EXPECT_EQ(outputs.size(), 1U);
    EXPECT_TRUE(runtime.reset_callback_counts.empty());
    ++runtime.callback_calls;
    completion.set_value(status);
  };
  ASSERT_EQ(executor.PushRunArgs(QueuedOm2Args(node, callback)), SUCCESS);
  executor.StartRunThread();
  const auto wait_status = finished.wait_for(std::chrono::seconds(5));
  if (wait_status != std::future_status::ready) {
    EXPECT_EQ(executor.Finalize(), SUCCESS);
  }
  ASSERT_EQ(wait_status, std::future_status::ready);
  EXPECT_EQ(finished.get(), SUCCESS);
  EXPECT_EQ(executor.Finalize(), SUCCESS);
  EXPECT_TRUE(node->GetLoadFlag());
  EXPECT_EQ(runtime.reset_callback_counts, (std::vector<size_t>{1U}));
}

TEST_F(UtestModelExecutorOm2Test, ExecuteGraphWithStream_Om2Mode_Success) {
  EnableOm2OnlineMode();

  ModelExecutor model_executor;
  EXPECT_EQ(model_executor.Initialize({}, 0), SUCCESS);

  auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  compute_graph->SetGraphUnknownFlag(true);
  GeRootModelPtr ge_root_model = MakeShared<GeRootModel>();
  EXPECT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);

  GeModelPtr ge_model = MakeShared<GeModel>();
  ge_model->SetGraph(compute_graph);
  ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);

  GraphId graph_id = 4002;
  GraphNodePtr graph_node = MakeShared<ge::GraphNode>(graph_id);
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

TEST_F(UtestModelExecutorOm2Test, ExternalExecuteGraphLoadsAndExecutesWithoutModelFormat) {
  GetThreadLocalContext().SetGraphOption({});
  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  auto root = MakeShared<GeRootModel>();
  const GraphId graph_id = 4003U;
  auto node = MakeShared<GraphNode>(graph_id);
  node->SetGraph(GraphUtilsEx::ExecuteGraph2Graph(std::make_shared<ExecuteGraph>("external_execute")));
  node->SetGeRootModel(root);
  root->SetOm2ModelData(std::make_shared<gert::GertModelData>(MakeOm2ModelDataWithFakeSo(fake_so_path_)));
  ASSERT_EQ(root->GetRootGraph(), nullptr);
  ASSERT_EQ(model_executor.LoadGraph(root, node), SUCCESS);
  std::vector<uint8_t> data(16U, 0U);
  std::vector<gert::Tensor> inputs(1U);
  std::vector<gert::Tensor> outputs(1U);
  inputs[0].SetPlacement(gert::kOnDeviceHbm);
  inputs[0].SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));
  outputs[0].SetPlacement(gert::kOnDeviceHbm);
  outputs[0].SetData(gert::TensorData(data.data(), nullptr, data.size(), gert::kOnDeviceHbm));
  int stream_token = 0;
  EXPECT_EQ(model_executor.ExecuteGraphWithStream(node, graph_id, &stream_token, inputs, outputs), SUCCESS);
  EXPECT_EQ(model_executor.UnloadGraph(root, graph_id, true), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}

namespace {
constexpr char kOm2MasterVendor[] = "/opp/vendors/om2_load_ut/op_impl/ai_core/tbe/op_master_device/lib";
constexpr char kOm2MasterName[] = "libcust_opmaster.so";
constexpr char kOm2MasterPayload[] = "om2-op-master-memory-ut";

class Om2OpMasterLoadUT : public testing::Test {
 protected:
  void SetUp() override {
    current_ = this;
    EnableOm2OnlineMode();
    auto &manager = ModelManager::GetInstance();
    const std::lock_guard<std::mutex> lock(manager.op_master_device_mutex_);
    bins_ = manager.cust_op_master_so_names_to_bin_;
    names_ = manager.cust_op_master_so_names_to_unique_name_;
    contents_ = manager.cust_op_master_so_datas_to_name_;
    MOCKER(ModelUtils::SetDevice).stubs().will(returnValue(SUCCESS));
    MOCKER_CPP(&Om2ModelManager::LoadModel).stubs().will(invoke(ObserveLoadModel));
  }
  void TearDown() override {
    GlobalMockObject::verify();
    GlobalMockObject::reset();
    auto &manager = ModelManager::GetInstance();
    const std::lock_guard<std::mutex> lock(manager.op_master_device_mutex_);
    manager.cust_op_master_so_names_to_bin_ = bins_;
    manager.cust_op_master_so_names_to_unique_name_ = names_;
    manager.cust_op_master_so_datas_to_name_ = contents_;
    current_ = nullptr;
  }
  void MakeRoot(const bool with_static) {
    root_ = std::make_shared<GeRootModel>();
    root_->SetRootGraph(std::make_shared<ComputeGraph>("om2_memory_load"));
    root_->GetRootGraph()->SetGraphUnknownFlag(true);
    root_->SetModelId(INVALID_MODEL_ID);
    root_->SetCurModelId(INVALID_MODEL_ID);
    root_->SetOm2ModelData(std::make_shared<gert::GertModelData>());
    auto main = std::make_shared<GeModel>();
    main->SetGraph(root_->GetRootGraph());
    main->SetModelId(INVALID_MODEL_ID);
    root_->SetSubgraphInstanceNameToModel("main", main);
    if (with_static) {
      auto sub = std::make_shared<GeModel>();
      sub->SetGraph(std::make_shared<ComputeGraph>("static_part"));
      sub->SetModelId(INVALID_MODEL_ID);
      root_->SetSubgraphInstanceNameToModel("static", sub);
      root_->SetGraphToStaticModels({{"static_part", sub}});
    }
  }
  void AddDeviceSo() {
    auto tasks = std::make_shared<domi::ModelTaskDef>();
    auto *task = tasks->add_task();
    task->set_type(static_cast<uint32_t>(ModelTaskType::MODEL_TASK_PREPROCESS_KERNEL));
    task->mutable_kernel()->set_so_name(std::string(kOm2MasterVendor) + "/" + kOm2MasterName);
    root_->GetSubgraphInstanceNameToModel().at("static")->SetModelTaskDef(tasks);
    constexpr uint32_t size = sizeof(kOm2MasterPayload) - 1U;
    auto data = std::make_unique<char[]>(size);
    std::copy_n(kOm2MasterPayload, size, data.get());
    root_->op_so_store_.AddKernel(
        std::make_shared<OpSoBin>(kOm2MasterName, kOm2MasterVendor, std::move(data), size, SoBinType::kOpMasterDevice));
    expect_bin_ = true;
  }
  Status Load() {
    node_ = std::make_shared<GraphNode>(9001U + static_cast<uint32_t>(load_calls_));
    node_->SetGeRootModel(root_);
    const auto status = executor_.LoadOm2Graph(root_, node_, nullptr, nullptr);
    EXPECT_EQ(node_->GetLoadFlag(), status == SUCCESS);
    return status;
  }
  void CheckDeviceSo(const uint32_t model_id) {
    auto &manager = ModelManager::GetInstance();
    const auto name =
        manager.GetCustTilingDeviceUniqueSoName(model_id, std::string(kOm2MasterVendor) + "/" + kOm2MasterName);
    ASSERT_FALSE(name.empty());
    const auto bin = manager.GetCustTilingDeviceSoBin(name);
    ASSERT_NE(bin, nullptr);
    EXPECT_EQ(bin->GetBinDataSize(), sizeof(kOm2MasterPayload) - 1U);
    EXPECT_EQ(std::string(reinterpret_cast<const char *>(bin->GetBinData()), bin->GetBinDataSize()), kOm2MasterPayload);
  }
  static Status ObserveLoadModel(Om2ModelManager *, const uint32_t model_id, const gert::GertModelData &model_data,
                                 const gert::Om2ModelLoadArg &load_arg, uint64_t, void *) {
    auto &test = *current_;
    ++test.load_calls_;
    EXPECT_EQ(model_id, test.root_->GetModelId());
    EXPECT_EQ(load_arg.model_id, model_id);
    EXPECT_EQ(&model_data, test.root_->GetOm2ModelData().get());
    EXPECT_FALSE(test.node_->GetLoadFlag());
    if (!test.root_->GetGraphToStaticModels().empty()) {
      EXPECT_EQ(test.root_->GetCurModelId(), model_id);
      for (const auto &item : test.root_->GetSubgraphInstanceNameToModel()) {
        EXPECT_EQ(item.second->GetModelId(), model_id);
      }
    }
    if (test.expect_bin_) {
      test.CheckDeviceSo(model_id);
    }
    return SUCCESS;
  }
  inline static Om2OpMasterLoadUT *current_ = nullptr;
  GraphOptionsGuard options_;
  ModelExecutor executor_;
  GeRootModelPtr root_;
  GraphNodePtr node_;
  size_t load_calls_ = 0U;
  bool expect_bin_ = false;
  std::unordered_map<std::string, OpSoBinPtr> bins_;
  std::unordered_map<std::string, std::string> names_, contents_;
};
}  // namespace

TEST_F(Om2OpMasterLoadUT, RegistersDeviceSoAndAlignsStaticIdsBeforeLoadingWithExistingId) {
  MakeRoot(true);
  AddDeviceSo();
  uint32_t reserved = INVALID_MODEL_ID;
  ModelManager::GetInstance().GenModelId(reserved);
  root_->SetModelId(reserved);
  ASSERT_EQ(Load(), SUCCESS);
  EXPECT_EQ(load_calls_, 1U);
  EXPECT_EQ(root_->GetModelId(), reserved);
  uint32_t next = INVALID_MODEL_ID;
  ModelManager::GetInstance().GenModelId(next);
  EXPECT_EQ(next, reserved + 1U);
}

TEST_F(Om2OpMasterLoadUT, AutomaticOm2IdsShareTheModelManagerSequence) {
  uint32_t before = INVALID_MODEL_ID;
  ModelManager::GetInstance().GenModelId(before);
  for (uint32_t i = 1U; i <= 2U; ++i) {
    MakeRoot(false);
    ASSERT_EQ(Load(), SUCCESS);
    EXPECT_EQ(root_->GetModelId(), before + i);
  }
  uint32_t after = INVALID_MODEL_ID;
  ModelManager::GetInstance().GenModelId(after);
  EXPECT_EQ(after, before + 3U);
  EXPECT_EQ(load_calls_, 2U);
}

TEST_F(Om2OpMasterLoadUT, EmptyStaticMapSkipsDeviceSoInitialization) {
  MakeRoot(false);
  MOCKER_CPP(&ModelManager::InitOpMasterDeviceSo).expects(exactly(0));
  EXPECT_EQ(Load(), SUCCESS);
  EXPECT_EQ(load_calls_, 1U);
  EXPECT_EQ(root_->GetCurModelId(), INVALID_MODEL_ID);
  EXPECT_EQ(root_->GetSubgraphInstanceNameToModel().at("main")->GetModelId(), INVALID_MODEL_ID);
}

TEST_F(Om2OpMasterLoadUT, TasklessStaticModelsSkipBinaryCollection) {
  MakeRoot(true);
  MOCKER(ModelUtils::GetOpMasterDevice).expects(exactly(0));
  EXPECT_EQ(Load(), SUCCESS);
  EXPECT_EQ(load_calls_, 1U);
  EXPECT_TRUE(root_->GetOpMasterDeviceSoSet().empty());
  EXPECT_EQ(root_->GetSoInOmFlag(), 0U);
  EXPECT_EQ(ModelManager::GetInstance().cust_op_master_so_names_to_bin_.size(), bins_.size());
}

TEST_F(Om2OpMasterLoadUT, InitializationFailurePreservesStatusAndPreventsLoading) {
  MakeRoot(true);
  MOCKER_CPP(&ModelManager::InitOpMasterDeviceSo).stubs().will(returnValue(145000U));
  EXPECT_EQ(Load(), 145000U);
  EXPECT_EQ(load_calls_, 0U);
  EXPECT_FALSE(node_->GetLoadFlag());
}

}  // namespace ge
