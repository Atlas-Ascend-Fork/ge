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
#include "es_ge_test_ops_c.h"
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

  void RunAsyncAndCheckFailedCallback(UserGraphControl &ctrl, std::vector<gert::Tensor> &inputs) {
    std::mutex done_mutex;
    std::condition_variable done_cv;
    int32_t callback_count = 0;
    Status callback_status = SUCCESS;
    bool outputs_empty = false;
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      const std::lock_guard<std::mutex> lock(done_mutex);
      ++callback_count;
      callback_status = status;
      outputs_empty = outputs.empty();
      done_cv.notify_all();
    };
    auto task = MakeUnique<UserGraphExecution>(0U, inputs, callback, 0);
    ctrl.RunGraphAsync(task);

    // 先等待首次回调，确保调度线程已将任务提交到 worker 并递增过 in_flight_tasks_
    bool notified = false;
    {
      std::unique_lock<std::mutex> lock(done_mutex);
      notified = done_cv.wait_for(lock, std::chrono::seconds(5), [&]() { return callback_count > 0; });
    }
    // 再等待 worker 排空，确保任何潜在的迟到/二次回调已结束且无并发写
    bool drained = false;
    {
      std::unique_lock<std::mutex> lock(ctrl.in_flight_mutex_);
      drained =
          ctrl.in_flight_cv_.wait_for(lock, std::chrono::seconds(3), [&]() { return ctrl.in_flight_tasks_ == 0U; });
    }
    EXPECT_TRUE(notified);
    ASSERT_TRUE(drained);
    {
      const std::lock_guard<std::mutex> lock(done_mutex);
      EXPECT_EQ(callback_count, 1);
      EXPECT_EQ(callback_status, FAILED);
      EXPECT_TRUE(outputs_empty);
    }
    EXPECT_EQ(ctrl.Finalize(), SUCCESS);
    {
      const std::lock_guard<std::mutex> lock(done_mutex);
      EXPECT_EQ(callback_count, 1);
    }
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

TEST_F(UserGraphControlUT, RunGraphAsync_AutoFuseSymEngineException_NotifiesCallbackInsteadOfHang) {
  // slow_test_limit = 3000，首次执行包含 AutoFuse 符号推导、图编译和模型加载。
  const auto binary_broadcast_infer = [](Operator &op) -> graphStatus {
    auto op_desc = OpDescUtils::GetOpDescFromOperator(op);
    if (op_desc == nullptr) {
      return GRAPH_FAILED;
    }
    const auto x2_desc = op_desc->GetInputDescPtr(1U);
    auto out_desc = op_desc->MutableOutputDesc(0U);
    if (x2_desc == nullptr || out_desc == nullptr) {
      return GRAPH_FAILED;
    }
    out_desc->SetShape(x2_desc->GetShape());
    out_desc->SetOriginShape(x2_desc->GetOriginShape());
    out_desc->SetDataType(x2_desc->GetDataType());
    out_desc->SetOriginDataType(x2_desc->GetOriginDataType());
    return GRAPH_SUCCESS;
  };
  const auto equal_infer = [binary_broadcast_infer](Operator &op) -> graphStatus {
    if (binary_broadcast_infer(op) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }
    auto op_desc = OpDescUtils::GetOpDescFromOperator(op);
    auto out_desc = op_desc->MutableOutputDesc(0U);
    out_desc->SetDataType(DT_BOOL);
    out_desc->SetOriginDataType(DT_BOOL);
    return GRAPH_SUCCESS;
  };
  const auto cast_infer = [](Operator &op) -> graphStatus {
    auto op_desc = OpDescUtils::GetOpDescFromOperator(op);
    if (op_desc == nullptr) {
      return GRAPH_FAILED;
    }
    const auto in_desc = op_desc->GetInputDescPtr(0U);
    auto out_desc = op_desc->MutableOutputDesc(0U);
    if (in_desc == nullptr || out_desc == nullptr) {
      return GRAPH_FAILED;
    }
    out_desc->SetShape(in_desc->GetShape());
    out_desc->SetOriginShape(in_desc->GetOriginShape());
    int64_t dst_type = static_cast<int64_t>(DT_INT32);
    (void)AttrUtils::GetInt(op_desc, "dst_type", dst_type);
    const DataType target_dtype = static_cast<DataType>(dst_type);
    out_desc->SetDataType(target_dtype);
    out_desc->SetOriginDataType(target_dtype);
    return GRAPH_SUCCESS;
  };
  auto &info_stores = const_cast<std::map<std::string, OpsKernelInfoStorePtr> &>(
      OpsKernelManager::GetInstance().GetAllOpsKernelInfoStores());
  const auto install_op = [&info_stores](const EnvInstaller &op) {
    op.Install();
    op.InstallTo(info_stores);
  };
  install_op(FakeOp("Minimum")
                 .Inputs({"x1", "x2"})
                 .Outputs({"y"})
                 .InfoStoreAndBuilder("AIcoreEngine")
                 .InferShape(binary_broadcast_infer));
  install_op(FakeOp("Maximum")
                 .Inputs({"x1", "x2"})
                 .Outputs({"y"})
                 .InfoStoreAndBuilder("AIcoreEngine")
                 .InferShape(binary_broadcast_infer));
  install_op(
      FakeOp("Equal").Inputs({"x1", "x2"}).Outputs({"y"}).InfoStoreAndBuilder("AIcoreEngine").InferShape(equal_infer));
  install_op(FakeOp("Cast")
                 .Inputs({"x"})
                 .Outputs({"y"})
                 .AttrsDef("dst_type", static_cast<int64_t>(DT_INT32))
                 .InfoStoreAndBuilder("AIcoreEngine")
                 .InferShape(cast_infer));
  OpsKernelManager::GetInstance().RefreshOpsKernelInfo();

  auto *builder = EsCreateGraphBuilder("autofuse_symengine_exc");
  ASSERT_NE(builder, nullptr);
  auto *data0 = EsCreateGraphInputWithDetails(builder, 0, "data0", nullptr, C_DataType::C_DT_INT32,
                                              C_Format::C_FORMAT_ND, nullptr, 0);
  const int32_t const_one_val = 1;
  const int32_t const_zero_val = 0;
  const int64_t const_dims = 1;
  auto *const_one_min = EsCreateConstInt32(builder, &const_one_val, &const_dims, 1);
  auto *const_zero_clip = EsCreateConstInt32(builder, &const_zero_val, &const_dims, 1);
  auto *const_one_eq = EsCreateConstInt32(builder, &const_one_val, &const_dims, 1);
  auto *const_zero_out = EsCreateConstInt32(builder, &const_zero_val, &const_dims, 1);
  auto *min_node_t = EsGreaterEqual(const_one_min, data0);
  auto *max_clip_t = EsGreaterEqual(const_zero_clip, min_node_t);
  auto *equal_t = EsGreaterEqual(const_one_eq, max_clip_t);
  auto *cast_t = EsCast(equal_t, DT_INT32);
  auto *max_out_t = EsGreaterEqual(const_zero_out, cast_t);
  ASSERT_EQ(EsSetGraphOutput(max_out_t, 0), 0);
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(builder)));
  EsDestroyGraphBuilder(builder);
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  ASSERT_NE(compute_graph, nullptr);
  ASSERT_EQ(compute_graph->TopologicalSorting(), GRAPH_SUCCESS);

  const std::vector<const char *> op_types = {"Minimum", "Maximum", "Equal", "Maximum"};
  size_t op_idx = 0U;
  NodePtr equal_node;
  NodePtr cast_node;
  for (const auto &node : compute_graph->GetAllNodes()) {
    if (node->GetType() == "Cast") {
      cast_node = node;
      continue;
    }
    if (node->GetType() != "GreaterEqual") {
      continue;
    }
    ASSERT_LT(op_idx, op_types.size());
    node->GetOpDesc()->SetType(op_types[op_idx]);
    if (op_idx == 2U) {
      equal_node = node;
    }
    ++op_idx;
  }
  ASSERT_EQ(op_idx, op_types.size());
  ASSERT_NE(equal_node, nullptr);
  ASSERT_NE(cast_node, nullptr);

  auto data0_node = compute_graph->FindNode("data0");
  ASSERT_NE(data0_node, nullptr);
  const GeShape shape_1x4({1, 4});
  auto *data0_desc = data0_node->GetOpDesc().get();
  data0_desc->MutableInputDesc(0U)->SetShape(shape_1x4);
  data0_desc->MutableInputDesc(0U)->SetOriginShape(shape_1x4);
  data0_desc->MutableInputDesc(0U)->SetDataType(DT_INT32);
  data0_desc->MutableInputDesc(0U)->SetOriginDataType(DT_INT32);
  data0_desc->MutableOutputDesc(0U)->SetShape(shape_1x4);
  data0_desc->MutableOutputDesc(0U)->SetOriginShape(shape_1x4);
  data0_desc->MutableOutputDesc(0U)->SetDataType(DT_INT32);
  data0_desc->MutableOutputDesc(0U)->SetOriginDataType(DT_INT32);
  data0_desc->MutableOutputDesc(0U)->SetPlacement(kPlacementHost);

  for (const auto &node : compute_graph->GetAllNodes()) {
    if (node->GetType() == "Minimum" || node->GetType() == "Maximum") {
      auto desc = node->GetOpDesc();
      desc->MutableInputDesc(0U)->SetDataType(DT_INT32);
      desc->MutableInputDesc(1U)->SetDataType(DT_INT32);
      desc->MutableOutputDesc(0U)->SetDataType(DT_INT32);
      desc->MutableOutputDesc(0U)->SetShape(shape_1x4);
      desc->MutableOutputDesc(0U)->SetOriginShape(shape_1x4);
    }
  }
  equal_node->GetOpDesc()->MutableInputDesc(0U)->SetDataType(DT_INT32);
  equal_node->GetOpDesc()->MutableInputDesc(1U)->SetDataType(DT_INT32);
  equal_node->GetOpDesc()->MutableOutputDesc(0U)->SetDataType(DT_BOOL);
  equal_node->GetOpDesc()->MutableOutputDesc(0U)->SetShape(shape_1x4);
  equal_node->GetOpDesc()->MutableOutputDesc(0U)->SetOriginShape(shape_1x4);
  cast_node->GetOpDesc()->MutableInputDesc(0U)->SetDataType(DT_BOOL);
  cast_node->GetOpDesc()->MutableOutputDesc(0U)->SetDataType(DT_INT32);
  cast_node->GetOpDesc()->MutableOutputDesc(0U)->SetShape(shape_1x4);
  cast_node->GetOpDesc()->MutableOutputDesc(0U)->SetOriginShape(shape_1x4);

  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  ASSERT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  std::vector<gert::Tensor> inputs(1U);
  TensorCheckUtils::ConstructGertTensor(inputs[0], {1, 4}, DT_INT32, FORMAT_ND, gert::TensorPlacement::kOnHost);
  auto *input_data = reinterpret_cast<int32_t *>(inputs[0].GetAddr());
  ASSERT_NE(input_data, nullptr);
  input_data[0] = 0;
  input_data[1] = 1;
  input_data[2] = 2;
  input_data[3] = -1;

  std::mutex done_mutex;
  std::condition_variable done_cv;
  bool callback_called = false;
  Status callback_status = SUCCESS;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    (void)outputs;
    const std::lock_guard<std::mutex> lock(done_mutex);
    callback_called = true;
    callback_status = status;
    done_cv.notify_all();
  };
  auto task = MakeUnique<UserGraphExecution>(0U, inputs, callback, 0);
  ctrl->RunGraphAsync(task);

  bool notified = false;
  {
    std::unique_lock<std::mutex> lock(done_mutex);
    notified = done_cv.wait_for(lock, std::chrono::seconds(5), [&]() { return callback_called; });
  }
  EXPECT_TRUE(notified) << "RunGraphAsync callback was never invoked (exception swallowed by packaged_task)";
  if (notified) {
    EXPECT_EQ(callback_status, SUCCESS);
  }
  EXPECT_EQ(ctrl->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraphAsync_CompileThrowsException_NotifiesCallbackOnceAndRecovers) {
  auto &info_stores = const_cast<std::map<std::string, OpsKernelInfoStorePtr> &>(
      OpsKernelManager::GetInstance().GetAllOpsKernelInfoStores());
  const auto throw_infer = [](Operator &) -> graphStatus { throw std::runtime_error("mock compile exception"); };
  const FakeOp throw_op =
      FakeOp("ThrowInInferOp").Inputs({"x"}).Outputs({"y"}).InfoStoreAndBuilder("AIcoreEngine").InferShape(throw_infer);
  static_cast<const EnvInstaller &>(throw_op).Install();
  static_cast<const EnvInstaller &>(throw_op).InstallTo(info_stores);
  OpsKernelManager::GetInstance().RefreshOpsKernelInfo();

  auto *builder = EsCreateGraphBuilder("throw_in_infer");
  ASSERT_NE(builder, nullptr);
  auto *data0 = EsCreateGraphInputWithDetails(builder, 0, "data0", nullptr, C_DataType::C_DT_FLOAT,
                                              C_Format::C_FORMAT_ND, nullptr, 0);
  auto *relu_t = EsRelu(data0);
  ASSERT_EQ(EsSetGraphOutput(relu_t, 0), 0);
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(builder)));
  EsDestroyGraphBuilder(builder);
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  ASSERT_NE(compute_graph, nullptr);
  auto throw_node = compute_graph->FindFirstNodeMatchType("Relu");
  ASSERT_NE(throw_node, nullptr);
  throw_node->GetOpDesc()->SetType("ThrowInInferOp");
  const GeShape shape_2x2({2, 2});
  auto *data0_desc = compute_graph->FindNode("data0")->GetOpDesc().get();
  data0_desc->MutableInputDesc(0U)->SetShape(shape_2x2);
  data0_desc->MutableInputDesc(0U)->SetOriginShape(shape_2x2);
  data0_desc->MutableOutputDesc(0U)->SetShape(shape_2x2);
  data0_desc->MutableOutputDesc(0U)->SetOriginShape(shape_2x2);
  throw_node->GetOpDesc()->MutableOutputDesc(0U)->SetShape(shape_2x2);
  throw_node->GetOpDesc()->MutableOutputDesc(0U)->SetOriginShape(shape_2x2);

  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  ASSERT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  std::vector<gert::Tensor> inputs(1U);
  TensorCheckUtils::ConstructGertTensor(inputs[0], {2, 2}, DT_FLOAT, FORMAT_ND, gert::TensorPlacement::kOnHost);
  RunAsyncAndCheckFailedCallback(*ctrl, inputs);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(UserGraphControlUT, RunGraphAsync_CompileError_NotifiesCallbackOnceWithFailed) {
  auto *builder = EsCreateGraphBuilder("unregistered_engine_op");
  ASSERT_NE(builder, nullptr);
  auto *data0 = EsCreateGraphInputWithDetails(builder, 0, "data0", nullptr, C_DataType::C_DT_FLOAT,
                                              C_Format::C_FORMAT_ND, nullptr, 0);
  auto *relu_t = EsRelu(data0);
  ASSERT_EQ(EsSetGraphOutput(relu_t, 0), 0);
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(builder)));
  EsDestroyGraphBuilder(builder);
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  ASSERT_NE(compute_graph, nullptr);
  auto bad_node = compute_graph->FindFirstNodeMatchType("Relu");
  ASSERT_NE(bad_node, nullptr);
  bad_node->GetOpDesc()->SetType("UnregisteredEngineOpForUt");
  const GeShape shape_2x2({2, 2});
  auto *data0_desc = compute_graph->FindNode("data0")->GetOpDesc().get();
  data0_desc->MutableInputDesc(0U)->SetShape(shape_2x2);
  data0_desc->MutableInputDesc(0U)->SetOriginShape(shape_2x2);
  data0_desc->MutableOutputDesc(0U)->SetShape(shape_2x2);
  data0_desc->MutableOutputDesc(0U)->SetOriginShape(shape_2x2);
  bad_node->GetOpDesc()->MutableOutputDesc(0U)->SetShape(shape_2x2);
  bad_node->GetOpDesc()->MutableOutputDesc(0U)->SetOriginShape(shape_2x2);

  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  ASSERT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  CompileContext compile_context(graph_manager);
  auto ctrl = MakeUnique<UserGraphControl>(0U, compute_graph, compile_context, graph_manager,
                                           std::map<std::string, std::string>{});
  ASSERT_NE(ctrl, nullptr);
  ASSERT_EQ(ctrl->AddGraphInstance(), SUCCESS);

  std::vector<gert::Tensor> inputs(1U);
  TensorCheckUtils::ConstructGertTensor(inputs[0], {2, 2}, DT_FLOAT, FORMAT_ND, gert::TensorPlacement::kOnHost);
  RunAsyncAndCheckFailedCallback(*ctrl, inputs);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

}  // namespace ge
