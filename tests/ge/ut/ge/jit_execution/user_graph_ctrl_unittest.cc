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
#include <chrono>
#include "ge_graph_dsl/graph_dsl.h"
#include "es_ge_test_ops.h"
#include "graph/utils/graph_utils_ex.h"
#include "jit_execution/user_graph_ctrl.h"
#include "stub/gert_runtime_stub.h"
#include <vector>
#include "jit_share_graph.h"
#include "common/model/external_allocator_manager.h"
#include "ge/st/stubs/utils/mock_ops_kernel_builder.h"
#include "faker/space_registry_faker.h"
#include "common_setup.h"
#include "common/memory/tensor_trans_utils.h"
#include "graph/execute/model_executor.h"
#include "graph_metadef/depends/checker/tensor_check_utils.h"

using namespace testing;

namespace ge {
class UserGraphControlUT : public testing::Test {
 protected:
  void SetUp() override {
    const auto env_ptr = getenv("LD_PRELOAD");
    if (env_ptr != nullptr) {
      env = env_ptr;
      unsetenv("LD_PRELOAD");
    }
    CommonSetupUtil::CommonSetup();
    gert_stub_.GetKernelStub().StubTiling();
    RuntimeStub::Install(nullptr);  // gert的rts stub不能在多线程环境下工作，因此使用默认rts stub
    AclRuntimeStub::Install(nullptr);
    gert::SpaceRegistryFaker::CreateDefaultSpaceRegistry();
    std::map<std::string, std::string> options = {{ge::SOC_VERSION, "Ascend310"}};
    GetThreadLocalContext().SetGlobalOption(options);
  }
  void TearDown() override {
    CommonSetupUtil::CommonTearDown();
    gert_stub_.Clear();
    if (!env.empty()) {
      setenv("LD_PRELOAD", env.c_str(), 1);
    }
  }
  gert::GertRuntimeStub gert_stub_;
  std::string env;

  Status RunGraphAsyncSimpleImpl(uint32_t user_graph_id, UserGraphControl *ctrl, const std::vector<int64_t> &shape_dim,
                                 std::vector<gert::Tensor> &gert_inputs) {
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_EQ(status, SUCCESS);
      EXPECT_EQ(outputs.size(), 1);
      if (outputs.empty()) {
        return FAILED;
      }
      auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
      EXPECT_EQ(cur_dims, shape_dim);
      return SUCCESS;
    };
    auto task = MakeUnique<UserGraphExecution>(user_graph_id, gert_inputs, callback, 0);
    ctrl->RunGraphAsync(task);
    return SUCCESS;
  }

  Status RunGraphAsyncNoWaitImpl(uint32_t user_graph_id, UserGraphControl *ctrl, std::atomic_int32_t &callback_times,
                                 const std::vector<int64_t> &shape_dim, std::vector<gert::Tensor> &gert_inputs,
                                 std::mutex &cv_mutex, std::condition_variable &finish_condition) {
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_EQ(status, SUCCESS);
      EXPECT_EQ(outputs.size(), 1);
      if (outputs.empty()) {
        return FAILED;
      }
      auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
      EXPECT_EQ(cur_dims, shape_dim);
      callback_times.fetch_add(1);
      if (callback_times.load() == 10) {
        std::lock_guard<std::mutex> lk(cv_mutex);
        finish_condition.notify_all();
      }
      return SUCCESS;
    };

    auto task = MakeUnique<UserGraphExecution>(user_graph_id, gert_inputs, callback, 0);
    ctrl->RunGraphAsync(task);
    return SUCCESS;
  }

  Status RunGraphAsyncImpl(uint32_t user_graph_id, UserGraphControl *ctrl, std::atomic_int32_t &callback_times,
                           const std::vector<int64_t> &shape_dim, std::vector<gert::Tensor> &gert_inputs) {
    auto promise_ptr = std::make_shared<std::promise<Status>>();
    auto future = promise_ptr->get_future();

    const RunAsyncCallbackV2 callback = [&, promise_ptr](Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_EQ(status, SUCCESS);
      EXPECT_EQ(outputs.size(), 1);
      if (outputs.empty()) {
        return FAILED;
      }
      auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
      EXPECT_EQ(cur_dims, shape_dim);
      callback_times.fetch_add(1);
      promise_ptr->set_value(status);
      return SUCCESS;
    };
    auto task = MakeUnique<UserGraphExecution>(user_graph_id, gert_inputs, callback, 0);
    ctrl->RunGraphAsync(task);
    EXPECT_EQ(future.get(), SUCCESS);
    return SUCCESS;
  }
};

TEST_F(UserGraphControlUT, AddGraphInstance_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, GetSetCompiledFlag_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  graph_manager.AddGraph(user_graph_id, *graph.get(), {}, OmgContext());
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  EXPECT_FALSE(ctrl->GetCompiledFlag());
  ctrl->SetCompiledFlag(true);
  EXPECT_TRUE(ctrl->GetCompiledFlag());
  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, GetSetRunGraphMode_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});

  EXPECT_EQ(ctrl->GetRunGraphMode(), RunGraphMode::kRunGraphModeEnd);
  ctrl->SetRunGraphMode(RunGraphMode::kRunGraph);
  EXPECT_EQ(ctrl->GetRunGraphMode(), RunGraphMode::kRunGraph);
  ctrl->SetRunGraphMode(RunGraphMode::kRunGraphWithStreamAsync);
  EXPECT_EQ(ctrl->GetRunGraphMode(), RunGraphMode::kRunGraphWithStreamAsync);

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraph_StaticShape_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  std::vector<gert::Tensor> inputs(1U);
  TensorCheckUtils::ConstructGertTensor(inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
  std::vector<gert::Tensor> outputs;
  EXPECT_EQ(ctrl->RunGraph(inputs, outputs, 0U), SUCCESS);
  ASSERT_FALSE(outputs.empty());
  EXPECT_EQ(outputs[0].GetPlacement(), gert::TensorPlacement::kOnHost);
  EXPECT_EQ(TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape()), (std::vector<int64_t>{2, 3, 3, 2}));

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraph_GeTensor_StaticShape_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  TensorDesc tensor_desc(Shape({2, 3, 3, 2}), FORMAT_NCHW, DT_FLOAT);
  std::vector<float> input_data(2U * 3U * 3U * 2U, 0.0F);
  GeTensorDesc ge_tensor_desc = TensorAdapter::TensorDesc2GeTensorDesc(tensor_desc);
  GeTensor ge_input(ge_tensor_desc, reinterpret_cast<uint8_t *>(input_data.data()), input_data.size() * sizeof(float));
  std::vector<ge::Tensor> inputs{TensorAdapter::AsTensor(ge_input)};
  std::vector<ge::Tensor> outputs;
  EXPECT_EQ(ctrl->CompileGraph(0U, inputs), SUCCESS);
  EXPECT_EQ(ctrl->RunGraph(inputs, outputs, 0U), SUCCESS);
  EXPECT_FALSE(outputs.empty());

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, DumpDebugJSONPrintBeforeCompileReturnsNotBuilt) {
  GraphManager graph_manager;
  CompileContext compile_context(graph_manager);
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  UserGraphControl ctrl(0U, GraphUtilsEx::GetComputeGraph(*graph), compile_context, graph_manager, {});
  AscendString result;
  EXPECT_EQ(ctrl.DumpDebugJSONPrint(0U, result), GE_GRAPH_NOT_BUILT);
}

TEST_F(UserGraphControlUT, RunGraphWithStreamAsync_GeTensor_Success) {
  // slow_test_limit=3000，首次执行包含 Guard 编译和模型加载。
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  GeTensorDesc tensor_desc(GeShape({2, 3, 3, 2}), FORMAT_NCHW, DT_FLOAT);
  tensor_desc.SetPlacement(kPlacementHost);
  std::vector<float> input_data(2U * 3U * 3U * 2U, 0.0F);
  std::vector<GeTensor> inputs{
      GeTensor(tensor_desc, reinterpret_cast<uint8_t *>(input_data.data()), input_data.size() * sizeof(float))};
  GeTensorDesc output_desc(tensor_desc);
  output_desc.SetPlacement(kPlacementDevice);
  alignas(32) float output_data[36] = {};
  std::vector<GeTensor> outputs(1U);
  outputs[0].SetTensorDesc(output_desc);
  auto *output_addr = reinterpret_cast<uint8_t *>(output_data);
  ASSERT_EQ(outputs[0].SetData(output_addr, sizeof(output_data), [](uint8_t *) {}), GRAPH_SUCCESS);
  EXPECT_EQ(ctrl->RunGraphWithStreamAsync(nullptr, inputs, outputs, 0U), SUCCESS);
  ASSERT_EQ(outputs.size(), 1U);
  EXPECT_EQ(outputs[0].GetData().data(), output_addr);
  EXPECT_TRUE(ctrl->GetLoadFlag());

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, AddGraphInstance_MultiThread_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  ThreadPool thread_pool("tset", 8);
  std::vector<std::future<Status>> futs;
  for (size_t i = 0u; i < 10; ++i) {
    auto fut = thread_pool.commit([&ctrl, this]() -> Status {
      EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);
      return SUCCESS;
    });
    EXPECT_TRUE(fut.valid());
    futs.emplace_back(std::move(fut));
  }
  for (auto &fut : futs) {
    EXPECT_EQ(fut.get(), SUCCESS);
  }
  // todo check log

  thread_pool.Destroy();
  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, AddGraphInstance_IncreasesJitWorkersToExecutorLimit) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);

  for (uint32_t i = 0U; i < kDefaultJitExeThreadPoolSize + 2U; ++i) {
    ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);
    const uint32_t expected_workers = std::min(i + 1U, kDefaultJitExeThreadPoolSize);
    EXPECT_EQ(ctrl->jit_exe_thread_pool_.GetThreadNum(), expected_workers);
  }

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, AddGraphInstance_ConcurrentGrowthHasNoDuplicateWorkers) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);

  ThreadPool thread_pool("test", kDefaultJitExeThreadPoolSize);
  std::vector<std::future<Status>> futures;
  for (uint32_t i = 0U; i < kDefaultJitExeThreadPoolSize + 2U; ++i) {
    futures.emplace_back(thread_pool.commit([&ctrl]() { return ctrl->AddGraphInstance(); }));
  }
  for (auto &future : futures) {
    EXPECT_EQ(future.get(), SUCCESS);
  }

  EXPECT_EQ(ctrl->jit_executor_pool_.Size(), kDefaultJitExeThreadPoolSize + 2U);
  EXPECT_EQ(ctrl->jit_exe_thread_pool_.GetThreadNum(), kDefaultJitExeThreadPoolSize);

  thread_pool.Destroy();
  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraphAsync_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  // prepare run task
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  std::vector<gert::Tensor> gert_inputs(1U);
  TensorCheckUtils::ConstructGertTensor(gert_inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };

  auto task = MakeUnique<UserGraphExecution>(user_graph_id, gert_inputs, callback, 0);

  ctrl->RunGraphAsync(task);

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}
TEST_F(UserGraphControlUT, RunGraphAsync_Failed) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  // prepare run task
  std::vector<int64_t> shape_dim = {2, -3, 3, 2};  // invalid shape
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));  // todo check tfa set origin shape?
  Tensor tensor(td);
  std::vector<Tensor> inputs{std::move(tensor)};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_NE(status, SUCCESS);
    return SUCCESS;
  };
  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  auto task = MakeUnique<UserGraphExecution>(user_graph_id, gert_inputs, callback, 0);
  ctrl->RunGraphAsync(task);

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

/**
 * 测试有10个jit实例的时候，执行接口被多线程调用
 * 预期，多个执行请求被并发执行
 * 测试条件：(1)add graph调用10次。表示只有10个jit executor
 *         (2)RunGraphAsync设置10个并发调用
 * 预期： callback函数被执行了10次。表示执行了10次
 * */
TEST_F(UserGraphControlUT, RunGraphAsync_MultiThread_MultiJitInstance_Success) {
  gert::SpaceRegistryFaker::CreateDefaultSpaceRegistry();
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  ThreadPool thread_pool("tset", 8);
  std::vector<std::future<Status>> futs;
  for (size_t i = 0u; i < 10; ++i) {
    auto fut = thread_pool.commit([&ctrl, this]() -> Status {
      EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);
      return SUCCESS;
    });
    EXPECT_TRUE(fut.valid());
    futs.emplace_back(std::move(fut));
  }
  for (auto &fut : futs) {
    EXPECT_EQ(fut.get(), SUCCESS);
  }

  // prepare run task
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  std::vector<std::vector<gert::Tensor>> thread_2_gert_inputs;
  thread_2_gert_inputs.resize(10U);
  futs.clear();
  std::atomic_int32_t callback_times = 0;
  for (size_t i = 0u; i < 10; ++i) {
    std::vector<gert::Tensor> &gert_inputs = thread_2_gert_inputs[i];
    gert_inputs.resize(1U);
    TensorCheckUtils::ConstructGertTensor(gert_inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);

    auto fut = thread_pool.commit([&]() -> Status {
      return RunGraphAsyncImpl(user_graph_id, ctrl.get(), callback_times, shape_dim, gert_inputs);
    });
    EXPECT_TRUE(fut.valid());
    futs.emplace_back(std::move(fut));
  }
  for (auto &fut : futs) {
    EXPECT_EQ(fut.get(), SUCCESS);
  }

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
  EXPECT_EQ(callback_times.load(), 10);
}
/**
 * 测试只有1个jit实例的时候，执行接口被多线程调用
 * 预期，多个执行请求被串行执行
 * 测试条件：(1)add graph只调用1次。表示只有1个jit executor
 *         (2)RunGraphAsync设置10个并发调用
 * 预期： callback函数被执行了10次。表示串行执行了10次（因为只有1个jit executor)
 * */
TEST_F(UserGraphControlUT, RunGraphAsync_MultiThread_OneJitInstance_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  // one jit instance
  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  ThreadPool thread_pool("tset", 8);
  std::vector<std::future<Status>> futs;

  std::mutex cv_mutex;
  std::condition_variable finish_condition;

  // prepare run task
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  std::vector<std::vector<gert::Tensor>> thread_2_gert_inputs;
  thread_2_gert_inputs.resize(10U);
  futs.clear();
  std::atomic_int32_t callback_times = 0;

  for (size_t i = 0u; i < 10; ++i) {
    std::vector<gert::Tensor> &gert_inputs = thread_2_gert_inputs[i];
    gert_inputs.resize(1U);
    TensorCheckUtils::ConstructGertTensor(gert_inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);

    auto fut = thread_pool.commit([&]() -> Status {
      return RunGraphAsyncNoWaitImpl(user_graph_id, ctrl.get(), callback_times, shape_dim, gert_inputs, cv_mutex,
                                     finish_condition);
    });
    EXPECT_TRUE(fut.valid());
    futs.emplace_back(std::move(fut));
  }
  for (auto &fut : futs) {
    EXPECT_EQ(fut.get(), SUCCESS);
  }
  std::unique_lock<std::mutex> cv_lock(cv_mutex);
  finish_condition.wait(cv_lock);
  cv_lock.unlock();
  EXPECT_EQ(callback_times.load(), 10);
  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraphAsync_StaticShape_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  // prepare run task
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  std::vector<gert::Tensor> gert_inputs(1U);
  TensorCheckUtils::ConstructGertTensor(gert_inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
  };

  auto task = MakeUnique<UserGraphExecution>(user_graph_id, gert_inputs, callback, 0);
  ctrl->RunGraphAsync(task);

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraphAsync_StaticShape_MultiThread_Success) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);
  ThreadPool thread_pool("tset", 8);
  std::vector<std::future<Status>> futs;
  for (size_t i = 0u; i < 10; ++i) {
    auto fut = thread_pool.commit([&ctrl, this]() -> Status {
      EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);
      return SUCCESS;
    });
    EXPECT_TRUE(fut.valid());
    futs.emplace_back(std::move(fut));
  }
  for (auto &fut : futs) {
    EXPECT_EQ(fut.get(), SUCCESS);
  }

  // prepare run task
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  std::vector<std::vector<gert::Tensor>> thread_2_gert_inputs;
  thread_2_gert_inputs.resize(10U);
  futs.clear();
  for (size_t i = 0u; i < 10; ++i) {
    std::vector<gert::Tensor> &gert_inputs = thread_2_gert_inputs[i];
    gert_inputs.resize(1U);
    TensorCheckUtils::ConstructGertTensor(gert_inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
    auto fut = thread_pool.commit(
        [&]() -> Status { return RunGraphAsyncSimpleImpl(user_graph_id, ctrl.get(), shape_dim, gert_inputs); });
    EXPECT_TRUE(fut.valid());
    futs.emplace_back(std::move(fut));
  }
  for (auto &fut : futs) {
    EXPECT_EQ(fut.get(), SUCCESS);
  }

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

/**
 * 测试调度线程的两个唤醒来源，保证不会因漏唤醒导致任务不执行：
 * 1. 无空闲执行器时提交任务，新增执行器后应被唤醒调度；
 * 2. 执行器忙时提交的任务，在 executor 归还空闲后应被继续调度。
 * 预期：2 个 callback 均被调用（超时保护仅用于避免用例挂死）。
 */
TEST_F(UserGraphControlUT, RunGraphAsync_DispatcherWakeup_NoTaskLost) {
  // 覆盖两处唤醒来源需初始化 GraphManager/ModelExecutor 并串行执行 2 个任务，CI 环境耗时超过默认 1000ms 阈值
  // slow_test_limit = 2000
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  CompileContext compile_context(graph_manager);

  std::map<std::string, std::string> graph_options;
  auto ctrl = MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context, graph_manager, graph_options);
  EXPECT_NE(ctrl, nullptr);

  constexpr size_t kTaskNum = 2U;
  std::vector<std::vector<gert::Tensor>> gert_inputs_holder(kTaskNum);
  std::vector<std::future<Status>> futures;
  const auto submit_task = [&](size_t index) {
    gert_inputs_holder[index].resize(1U);
    TensorCheckUtils::ConstructGertTensor(gert_inputs_holder[index][0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
    auto promise_ptr = std::make_shared<std::promise<Status>>();
    futures.emplace_back(promise_ptr->get_future());
    const RunAsyncCallbackV2 callback = [promise_ptr](Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_EQ(status, SUCCESS);
      EXPECT_EQ(outputs.size(), 1U);
      promise_ptr->set_value(status);
      return SUCCESS;
    };
    auto task = MakeUnique<UserGraphExecution>(user_graph_id, gert_inputs_holder[index], callback, 0);
    ctrl->RunGraphAsync(task);
  };

  // 场景1：先提交任务，此时没有空闲执行器，调度线程应等待；AddGraphInstance 后需被唤醒
  submit_task(0U);
  EXPECT_EQ(ctrl->AddGraphInstance(), SUCCESS);
  // 场景2：单执行器忙时继续提交任务，executor 归还空闲后需被唤醒
  submit_task(1U);
  for (auto &future : futures) {
    ASSERT_EQ(future.wait_for(std::chrono::seconds(10U)), std::future_status::ready);
    EXPECT_EQ(future.get(), SUCCESS);
  }

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, Finalize_DrainsQueuedTasksAndRejectsNewTasks) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*JitShareGraph::AllNormalNodes());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);
  auto *busy_executor = ctrl->jit_executor_pool_.GetIdleExecutor();
  ASSERT_NE(busy_executor, nullptr);  // 持有唯一 executor，确保后续任务确定性留在队列中

  constexpr size_t kTaskNum = 3U;
  std::atomic_int32_t callback_times{0};
  const RunAsyncCallbackV2 callback = [&callback_times](Status status, std::vector<gert::Tensor> &outputs) {
    ++callback_times;
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1U);
  };
  std::vector<gert::Tensor> inputs(1U);
  TensorCheckUtils::ConstructGertTensor(inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
  for (size_t i = 0U; i < kTaskNum; ++i) {
    auto task = MakeUnique<UserGraphExecution>(0U, inputs, callback, 0);
    ctrl->RunGraphAsync(task);
  }
  {
    std::lock_guard<std::mutex> lock(ctrl->add_execution_mutex_);
    ASSERT_EQ(ctrl->executions_.size(), kTaskNum);
  }

  ctrl->jit_executor_pool_.BackToIdle(busy_executor);
  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(callback_times.load(), static_cast<int32_t>(kTaskNum));
  {
    const std::lock_guard<std::mutex> lock(ctrl->in_flight_mutex_);
    EXPECT_EQ(ctrl->in_flight_tasks_, 0U);
  }

  std::atomic_int32_t rejected_times{0};
  const RunAsyncCallbackV2 rejected_callback = [&rejected_times](Status status, std::vector<gert::Tensor> &outputs) {
    ++rejected_times;
    EXPECT_EQ(status, GE_GRAPH_GRAPH_NOT_EXIST);
    EXPECT_TRUE(outputs.empty());
  };
  auto rejected_task = MakeUnique<UserGraphExecution>(0U, inputs, rejected_callback, 0);
  ctrl->RunGraphAsync(rejected_task);
  EXPECT_EQ(rejected_times.load(), 1);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, Finalize_WithoutExecutorRejectsQueuedTasks) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*JitShareGraph::AllNormalNodes());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);

  constexpr size_t kTaskNum = 2U;
  std::atomic_int32_t rejected_times{0};
  const RunAsyncCallbackV2 callback = [&rejected_times](Status status, std::vector<gert::Tensor> &outputs) {
    ++rejected_times;
    EXPECT_EQ(status, GE_GRAPH_GRAPH_NOT_EXIST);
    EXPECT_TRUE(outputs.empty());
  };
  std::vector<gert::Tensor> inputs(1U);
  TensorCheckUtils::ConstructGertTensor(inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
  for (size_t i = 0U; i < kTaskNum; ++i) {
    auto task = MakeUnique<UserGraphExecution>(0U, inputs, callback, 0);
    ctrl->RunGraphAsync(task);
  }

  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(rejected_times.load(), static_cast<int32_t>(kTaskNum));
  {
    const std::lock_guard<std::mutex> lock(ctrl->in_flight_mutex_);
    EXPECT_EQ(ctrl->in_flight_tasks_, 0U);
  }
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraphAsync_ReleasesTaskResourcesBeforeFinalize) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*JitShareGraph::AllNormalNodes());
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  constexpr int32_t kTaskNum = 4;
  std::atomic_int32_t callback_times{0};
  std::mutex done_mutex;
  std::condition_variable done_cv;
  std::atomic_int32_t released_tasks{0};
  std::mutex release_mutex;
  std::condition_variable release_cv;
  std::vector<std::weak_ptr<int32_t>> task_tokens;
  task_tokens.reserve(static_cast<size_t>(kTaskNum));

  std::vector<gert::Tensor> inputs(1U);
  TensorCheckUtils::ConstructGertTensor(inputs[0], {2, 3, 3, 2}, DT_FLOAT, FORMAT_NCHW);
  for (int32_t i = 0; i < kTaskNum; ++i) {
    std::shared_ptr<int32_t> token(new int32_t(i), [&](const int32_t *ptr) {
      delete ptr;
      if (++released_tasks == kTaskNum) {
        const std::lock_guard<std::mutex> lock(release_mutex);
        release_cv.notify_all();
      }
    });
    task_tokens.emplace_back(token);
    RunAsyncCallbackV2 callback = [token = std::move(token), &callback_times, &done_mutex, &done_cv](
                                      Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_EQ(status, SUCCESS);
      EXPECT_EQ(outputs.size(), 1U);
      if (++callback_times == kTaskNum) {
        const std::lock_guard<std::mutex> lock(done_mutex);
        done_cv.notify_all();
      }
    };
    auto task = MakeUnique<UserGraphExecution>(0U, inputs, callback, 0);
    ctrl->RunGraphAsync(task);
  }
  {
    std::unique_lock<std::mutex> lock(done_mutex);
    ASSERT_TRUE(done_cv.wait_for(lock, std::chrono::seconds(10), [&]() { return callback_times.load() == kTaskNum; }));
  }
  {
    std::unique_lock<std::mutex> lock(release_mutex);
    const bool all_released =
        release_cv.wait_for(lock, std::chrono::seconds(3), [&]() { return released_tasks.load() == kTaskNum; });
    EXPECT_TRUE(all_released);
  }
  EXPECT_EQ(released_tasks.load(), kTaskNum);
  for (const auto &weak_token : task_tokens) {
    EXPECT_TRUE(weak_token.expired());
  }
  {
    std::unique_lock<std::mutex> lock(ctrl->in_flight_mutex_);
    ASSERT_TRUE(
        ctrl->in_flight_cv_.wait_for(lock, std::chrono::seconds(3), [&]() { return ctrl->in_flight_tasks_ == 0U; }));
  }
  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

}  // namespace ge
