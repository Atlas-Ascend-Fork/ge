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
#include "ge_graph_dsl/graph_dsl.h"
#include "es_ge_test_ops.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/debug/ge_attr_define.h"
#define private public
#include "jit_execution/jit_executor.h"
#include "graph/load/model_manager/model_manager.h"
#include "graph/custom_op_factory.h"
#undef private public
#include <vector>
#include "jit_share_graph.h"
#include "common/model/external_allocator_manager.h"
#include "ge/ge_api.h"
#include "stub/gert_runtime_stub.h"
#include "stub/runtime_stub_impl.h"
#include "ge_running_env/dir_env.h"
#include "common_setup.h"
#include "jit_execution/utils/partitioner/binary_partitioner.h"
#include "graph/execute/model_executor.h"
#include "utils/taskdef_builder.h"
#include "api/aclgrph/option_utils.h"
#include "common/mem_conflict_share_graph.h"
#include "common/memory/tensor_trans_utils.h"
#include "error_codes/rt_error_codes.h"
#include "graph/optimize/symbolic/shape_env_guarder.h"
#include "compiler/graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_symbolizer.h"

using namespace testing;
using namespace ge;

class RuntimeMock : public gert::RuntimeStubImpl {
 public:
  rtError_t rtGetSocSpec(const char *label, const char *key, char *val, const uint32_t maxLen) override {
    (void)label;
    (void)key;
    (void)strcpy_s(val, maxLen, "fake");  // 用例不应该走自动融合
    return RT_ERROR_NONE;
  }
};

bool test_callback_called = false;
class JitExecutorUT : public testing::Test {
 protected:
  void SetUp() override {
    const auto env_ptr = getenv("LD_PRELOAD");
    if (env_ptr != nullptr) {
      env = env_ptr;
      unsetenv("LD_PRELOAD");
    }

    CommonSetupUtil::CommonSetup();
    auto &rts_stub = gert_stub_.GetAclRuntimeStub();
    gert_stub_.GetKernelStub().StubTiling();
    AclRuntimeStub::Install(&rts_stub);
    gert::SpaceRegistryFaker::CreateDefaultSpaceRegistryImpl2();
  }
  void TearDown() override {
    CommonSetupUtil::CommonTearDown();
    auto &rts_stub = gert_stub_.GetAclRuntimeStub();
    rts_stub.Clear();
    AclRuntimeStub::UnInstall(&rts_stub);
    if (!env.empty()) {
      setenv("LD_PRELOAD", env.c_str(), 1);
    }
  }
  gert::GertRuntimeStub gert_stub_;
  std::string env;
};

TEST_F(JitExecutorUT, CreateJitExecutor_Success) {
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 校验卸载资源成功
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);
  auto stream_after = rts_stub.GetAllRtStreams().at(0);
  EXPECT_EQ(stream_after, nullptr);
  auto allocator_after = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_EQ(allocator_after, nullptr);

  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

// to stub rts return fail when create stream
TEST_F(JitExecutorUT, CreateJitExecutor_Failed) {
  class MockBrokenRTS : public gert::AclRuntimeStubImpl {
    aclError aclrtCreateStream(aclrtStream *stream) {
      return -1;
    }
  };
  auto mock_runtime = std::make_shared<MockBrokenRTS>();
  AclRuntimeStub::Install(mock_runtime.get());

  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_EQ(jit_executor, nullptr);

  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
  mock_runtime->Clear();
}

/*
 * 构造一个最简单的图，该图无切分机会
 *       data
 *        |
 *       relu
 *        |
 *       relu1
 *        |
 *    netoutput
 */
TEST_F(JitExecutorUT, Run_DynamicShape_NoSlice_Success) {
  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  // 3 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 4 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));  // todo check tfa set origin shape?
  Tensor tensor(td);
  std::vector<Tensor> inputs{tensor};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };
  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);

  // 5 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, RunGraphAsyncAutoFuse) {
  AclRuntimeStub::Install(nullptr);
  EXPECT_EQ(GEInitialize(map<AscendString, AscendString>{}), SUCCESS);
  std::map<AscendString, AscendString> options;
  options["ge.inputBatchCpy"] = "1";
  const auto session_ptr = new Session(options);
  GraphId graph_id = 1;
  auto graph = JitShareGraph::OneAddNode();
  EXPECT_EQ(session_ptr->AddGraph(graph_id, *graph.get()), SUCCESS);

  std::vector<ge::Tensor> outputs;

  // invalid graph id
  // RunGraphAsync submit failed
  test_callback_called = false;
  auto callback = [](Status status, std::vector<ge::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    test_callback_called = true;
  };

  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> input_data_1(36, 0);
  tensor.SetData(reinterpret_cast<uint8_t *>(input_data_1.data()), 36 * sizeof(int64_t));
  std::vector<Tensor> inputs{tensor, tensor};

  // get graph_node fail
  EXPECT_NE(session_ptr->RunGraphAsync(10, inputs, nullptr), SUCCESS);
  // after RunGraphAsync run failed before, RunGraphAsync submit success
  EXPECT_EQ(session_ptr->RunGraphAsync(graph_id, inputs, callback), SUCCESS);
  size_t sleep_time_max = 5U;
  size_t sleep_time = 0U;
  while (!test_callback_called) {
    sleep(1);  // wait callback
    if (++sleep_time >= sleep_time_max) {
      break;
    }
  }
  EXPECT_EQ(test_callback_called, true);
  EXPECT_EQ(AclRuntimeStub::GetInstance()->input_mem_copy_batch_count_, 2);
  RuntimeStub::UnInstall(nullptr);
  AclRuntimeStub::GetInstance()->input_mem_copy_batch_count_ = 0;
  auto &rts_stub = gert_stub_.GetRtsRuntimeStub();
  RuntimeStub::Install(&rts_stub);
  delete session_ptr;
  EXPECT_EQ(GEFinalize(), SUCCESS);
  RTS_STUB_SETUP();
}

TEST_F(JitExecutorUT, RunGraphAsyncAutoFuseFallback) {
  class MockAclRuntime : public ge::AclRuntimeStub {
   public:
    aclError aclrtMemcpyBatch(void **dsts, size_t *destMax, void **srcs, size_t *sizes, size_t numBatches,
                              aclrtMemcpyBatchAttr *attrs, size_t *attrsIndexex, size_t numAttrs, size_t *failIndex) {
      return ACL_ERROR_RT_FEATURE_NOT_SUPPORT;
    }
  };
  auto mock_runtime = std::make_shared<MockAclRuntime>();
  ge::AclRuntimeStub::SetInstance(mock_runtime);

  EXPECT_EQ(GEInitialize(map<AscendString, AscendString>{}), SUCCESS);
  std::map<string, string> options;
  options["ge.inputBatchCpy"] = "1";
  OptionSetter batch_cpy_option(options);
  const auto session_ptr = new Session(map<AscendString, AscendString>{});
  GraphId graph_id = 1;
  const auto compute_graph = MakeShared<ComputeGraph>("test_graph");
  EXPECT_EQ(session_ptr->AddGraph(graph_id, GraphUtilsEx::CreateGraphFromComputeGraph(compute_graph)), SUCCESS);

  std::vector<ge::Tensor> inputs;
  std::vector<ge::Tensor> outputs;

  // invalid graph id
  // RunGraphAsync submit failed
  test_callback_called = false;
  auto callback = [](Status status, std::vector<ge::Tensor> &outputs) {
    EXPECT_NE(status, SUCCESS);
    test_callback_called = true;
  };

  std::vector<int64_t> input_data_1(2 * 2, 0);
  TensorDesc desc_1(Shape({2, 2}));
  desc_1.SetPlacement(Placement::kPlacementDevice);
  ge::Tensor input_tensor_1{desc_1};
  input_tensor_1.SetData(reinterpret_cast<uint8_t *>(input_data_1.data()), input_data_1.size() * sizeof(int64_t));
  inputs.emplace_back(input_tensor_1);

  std::vector<int64_t> input_data_2(2 * 2, 0);
  TensorDesc desc_2(Shape({2, 2}));
  desc_2.SetPlacement(Placement::kPlacementDevice);
  ge::Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  inputs.emplace_back(input_tensor_2);

  // get graph_node fail
  EXPECT_NE(session_ptr->RunGraphAsync(10, inputs, nullptr), SUCCESS);
  sleep(1);  // wait callback
  // after RunGraphAsync run failed before, RunGraphAsync submit success

  EXPECT_EQ(session_ptr->RunGraphAsync(graph_id, inputs, callback), SUCCESS);
  sleep(1);  // wait callback
  EXPECT_EQ(test_callback_called, true);
  RuntimeStub::UnInstall(nullptr);
  EXPECT_EQ(RuntimeStub::GetInstance()->input_mem_copy_batch_count_, 0);
  AclRuntimeStub::GetInstance()->input_mem_copy_batch_count_ = 0;
  auto &rts_stub = gert_stub_.GetRtsRuntimeStub();
  RuntimeStub::Install(&rts_stub);
  delete session_ptr;
  EXPECT_EQ(GEFinalize(), SUCCESS);
  RTS_STUB_SETUP();
}

/*
 * 构造一个最简单的图，该图无切分机会
 *       data
 *        |
 *       relu
 *        |
 *       relu1
 *        |
 *    netoutput
 */
TEST_F(JitExecutorUT, Run_StaticShape_NoSlice_Success) {
  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());

  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  // 3 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 4 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));  // todo check tfa set origin shape?
  Tensor tensor(td);
  std::vector<Tensor> inputs{tensor};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };

  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);

  // 5 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

/**
 *      data0
 *        |
 *       relu data1
 *        |     |
 *        reshape
 *        |
 *       relu1
 *        |
 *    netoutput
 **/
TEST_F(JitExecutorUT, run_success_when_input_graph_contain_one_reshape_node) {
  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::OneReshapeNode();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph, {}, true});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  // 2 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 3 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> input_data_2{2, 3, 3, 2};
  TensorDesc desc_2(Shape({4}), FORMAT_NCHW, DT_INT64);
  desc_2.SetOriginShape(Shape({4}));
  desc_2.SetPlacement(Placement::kPlacementHost);
  Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  std::vector<Tensor> inputs{tensor, input_tensor_2};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };

  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);

  // 4 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, run_success_when_input_graph_contain_one_reshape_node_with_host_cpu) {
  auto fe_optimizer = MakeShared<FakeAiCoreEngineOptimizer>();
  auto host_cpu_ops_kernel_builder = MakeShared<FakeHostcpuOpsKernelBuilder>("DNN_VM_HOST_CPU");
  auto fe_ops_kernel_builder = MakeShared<FakeAiCoreOpsKernelBuilder>("AIcoreEngine");
  GeRunningEnvFaker()
      .Reset()
      .Install(FakeEngine("DNN_VM_GE_LOCAL").KernelInfoStore("DNN_VM_GE_LOCAL_OP_STORE"))
      .Install(FakeEngine("DNN_VM_RTS").KernelInfoStore("DNN_VM_RTS_OP_STORE"))
      .Install(FakeEngine("DNN_VM_HOST_CPU")
                   .KernelInfoStore("DNN_VM_HOST_CPU_OP_STORE")
                   .GraphOptimizer("fe", fe_optimizer)
                   .KernelBuilder(host_cpu_ops_kernel_builder))
      .Install(FakeEngine("AIcoreEngine")
                   .KernelInfoStore("AIcoreEngine")
                   .GraphOptimizer("fe", fe_optimizer)
                   .KernelBuilder(fe_ops_kernel_builder))
      .Install(FakeOp(NETOUTPUT).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE"))
      .Install(FakeOp(CONSTANT).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE"))
      .Install(FakeOp(DATA).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE"))
      .Install(FakeOp(PARTITIONEDCALL).InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE"))
      .Install(FakeOp("Relu")
                   .Inputs({"x"})
                   .Outputs({"y"})
                   .InfoStoreAndBuilder("AIcoreEngine")
                   .InferShape(SingleIOForwardInfer))
      .Install(FakeOp(RESHAPE)
                   .Inputs({"x", "shape"})
                   .Outputs({"y"})
                   .AttrsDef("axis", 0)
                   .AttrsDef("num_axes", -1)
                   .InfoStoreAndBuilder("DNN_VM_GE_LOCAL_OP_STORE")
                   .InferShape(ReshapeInferFun))
      .Install(FakeOp(ADD)
                   .Inputs({"x1", "x2"})
                   .Outputs({"y"})
                   .InfoStoreAndBuilder("DNN_VM_HOST_CPU")
                   .InferShape(SingleIOForwardInfer));

  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::OneReshapeNodeWithHostInput();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph, {}, true});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  auto add = compute_graph->FindFirstNodeMatchType(ADD);
  ASSERT_NE(add, nullptr);
  add->GetOpDesc()->SetOpKernelLibName(kEngineNameHostCpu);

  // 2 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 3 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  td.SetPlacement(Placement::kPlacementHost);
  Tensor tensor(td);
  std::vector<int64_t> input_data_1(36, 0);
  tensor.SetData(reinterpret_cast<uint8_t *>(input_data_1.data()), 36 * sizeof(int64_t));
  std::vector<int64_t> input_data_2{2, 3, 3, 2};
  TensorDesc desc_2(Shape({4}), FORMAT_NCHW, DT_INT64);
  desc_2.SetOriginShape(Shape({4}));
  desc_2.SetPlacement(Placement::kPlacementHost);
  Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  std::vector<Tensor> inputs{tensor, tensor, input_tensor_2};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    ASSERT_EQ(status, SUCCESS);
    ASSERT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
  };

  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);

  // 4 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, run_success_when_input_graph_contain_one_reshape_two_relu_node) {
  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::OneReshapeNodeTwoRelu();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph, {}, true});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  // 2 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 3 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> input_data_1(36, 0);
  tensor.SetData(reinterpret_cast<uint8_t *>(input_data_1.data()), 36 * sizeof(int64_t));
  std::vector<int64_t> input_data_2{2, 3, 3, 2};
  TensorDesc desc_2(Shape({4}), FORMAT_NCHW, DT_INT64);
  desc_2.SetOriginShape(Shape({4}));
  desc_2.SetPlacement(Placement::kPlacementHost);
  Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  std::vector<int64_t> data3_shape_dim = {2, 3, 3};
  TensorDesc td3(Shape(data3_shape_dim), FORMAT_NCHW, DT_FLOAT);
  td3.SetOriginShape(Shape(data3_shape_dim));
  Tensor tensor3(td3);
  std::vector<Tensor> inputs{tensor, input_tensor_2, tensor3};
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 2);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };

  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);
  // 4 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

// 该用例放开需要解决：1、reshape算子原型中默认的attr定义；2、netout节点配置了ATTR_NAME_PARENT_NODE_INDEX属性
TEST_F(JitExecutorUT, run_success_when_input_graph_contain_two_reshape_node) {
  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::TwoReshapeNodeTwoRelu();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph, {}, true});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  // 2 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 3 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> input_data_2{2, 3, 3, 2};
  TensorDesc desc_2(Shape({4}), FORMAT_NCHW, DT_INT64);
  desc_2.SetOriginShape(Shape({4}));
  desc_2.SetPlacement(Placement::kPlacementHost);
  Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  std::vector<Tensor> inputs{tensor, input_tensor_2};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };

  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);

  // 4 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, run_success_when_input_graph_contain_two_reshape_one_const_node) {
  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::OneConstTwoReshapeNodeTwoRelu();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph, {}, true});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  // 2 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 3 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> input_data_2 = {2, 3, 3, 2};
  TensorDesc desc_2(Shape({4}), FORMAT_NCHW, DT_INT64);
  desc_2.SetOriginShape(Shape({4}));
  desc_2.SetPlacement(Placement::kPlacementHost);
  Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  std::vector<Tensor> inputs{tensor, input_tensor_2};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };

  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);

  // 4 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

// 该用例放开需要解决：1、unique算子原型中默认的attr定义；2、unique三类算子执行报错；3、切图前未作infershape
// TEST_F(JitExecutorUT, run_success_add_unique) {
//  // 1 准备构造jit executor的入参
//  uint64_t session_id = 0;
//  InnerSession inner_session(session_id, {});
//  EXPECT_EQ(inner_session.Initialize(), SUCCESS);
//  UserGraphExecutionQueue task_queue;
//  uint32_t user_graph_id = 0u;
//  auto graph = JitShareGraph::AddUniqueNode();
//  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
//  for(auto node : compute_graph->GetDirectNode()) {
//    std::cout << node->GetName() << std::endl;
//  }
//  auto unique_node1 = compute_graph->FindNode("Unique_1");
//  EXPECT_NE(unique_node1, nullptr);
//  unique_node1->GetOpDesc()->MutableInputDesc(0)->SetOriginShape(GeShape({-1, -1, -1, -1}));
//  unique_node1->GetOpDesc()->MutableInputDesc(0)->SetShape(GeShape({-1, -1, -1, -1}));
//  ExecutionOrder order({user_graph_id, compute_graph});
//  CompileContext compile_context(inner_session);
//  CompiledModelCache cmc(user_graph_id, compile_context, inner_session);
//  std::mutex tmp_mutex;
//
//  // 3 构造jit executor
//  auto jit_executor = JitExecutor::Create(inner_session, task_queue, order, compile_context, cmc, tmp_mutex);
//  EXPECT_NE(jit_executor, nullptr);
//  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
//  auto &rts_stub = gert_stub_.GetRtsRuntimeStub();
//  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1); // required 1 stream
//  auto stream = rts_stub.GetAllRtStreams().at(0);
//  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
//  EXPECT_NE(allocator, nullptr); // required 1 allocator
//
//  // 4 准备执行接口的入参并触发执行
//  std::vector<int64_t> output_shape_dim = {100};
//  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
//  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
//  td.SetOriginShape(Shape(shape_dim)); // todo check tfa set origin shape?
//  Tensor tensor(td);
//  std::vector<Tensor> inputs{tensor, tensor};
//  std::vector<Tensor> outputs;
//  const RunAsyncCallback callback = [&](Status status, std::vector<Tensor> &outputs) {
//    EXPECT_EQ(status, SUCCESS);
//    EXPECT_EQ(outputs.size(), 1);
//    EXPECT_EQ(outputs[0].GetTensorDesc().GetShape().GetDims(), output_shape_dim);
//    return SUCCESS;
//  };
//
//  UserGraphExecution task(inputs, callback);
//  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);
//
//  // 5 清理本用例相关资源
//  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
//  EXPECT_EQ(inner_session.Finalize(), SUCCESS);
//}

TEST_F(JitExecutorUT, CompilePreservesAllEpOptions) {
  OptionSetter option_setter(
      {{OPTION_GRAPH_KEY, ""}, {OPTION_GRAPH_COMPILER_CACHE_DIR, ""}, {OPTION_GRAPH_IO_MEM_ALLOC_MODE, "ByGE"}});
  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  GraphManager graph_manager;
  ASSERT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  const uint32_t user_graph_id = 0U;
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  const std::map<std::string, std::string> ep_options = {{OPTION_GRAPH_IO_MEM_ALLOC_MODE, "ByGE"},
                                                         {"ut.ep_only", "ep"}};
  ExecutionOrder order({user_graph_id, compute_graph, ep_options});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  ASSERT_NE(jit_executor, nullptr);

  TensorDesc td(Shape({2, 3, 3, 2}), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape({2, 3, 3, 2}));
  const std::vector<Tensor> inputs{Tensor(td)};
  std::vector<gert::Tensor> gert_inputs;
  ASSERT_EQ(TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs), SUCCESS);
  std::vector<GeTensor> ge_inputs;
  ASSERT_EQ(TensorTransUtils::GertTensors2GeTensors(gert_inputs, ge_inputs), SUCCESS);
  ExecutionPoint *ep = nullptr;
  ASSERT_EQ(order.FirstPoint(ge_inputs, ep), SUCCESS);
  ASSERT_NE(ep, nullptr);
  GuardedExecutionPoint *const gep = ep->FindOrCreateGuarded(gert_inputs);
  ASSERT_NE(gep, nullptr);
  ASSERT_EQ(jit_executor->Compile(inputs, gep, 0U), SUCCESS);

  const std::map<std::string, std::string> *const actual_options =
      graph_manager.GetGraphOptions(gep->GetCompiledGraphId());
  ASSERT_NE(actual_options, nullptr);
  EXPECT_EQ(actual_options->at(OPTION_GRAPH_IO_MEM_ALLOC_MODE), "ByGE");
  EXPECT_EQ(actual_options->at("ut.ep_only"), "ep");
  EXPECT_EQ(ep->GetEpGraphOptions(), ep_options);

  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, CompileAndLoadOnlyPassesWhitelistedEpOptions) {
  OptionSetter option_setter({{OPTION_GRAPH_KEY, ""}, {OPTION_GRAPH_COMPILER_CACHE_DIR, ""}});
  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  GraphManager graph_manager;
  ASSERT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  auto graph = JitShareGraph::AllNormalNodesStaticShape();
  const std::map<std::string, std::string> ep_options = {{OPTION_GRAPH_IO_MEM_ALLOC_MODE, "ByGE"},
                                                         {kDynamicDims, "128,128,128;64,64,64"},
                                                         {DYNAMIC_NODE_TYPE, "1"},
                                                         {OPTION_EXEC_DYNAMIC_EXECUTE_MODE, "dynamic_execute"},
                                                         {OPTION_EXEC_DATA_INPUTS_SHAPE_RANGE, "[-1,-1,-1,-1]"},
                                                         {SHAPE_GENERALIZED_BUILD_MODE, "shape_precise"},
                                                         {"ut.ep_only", "ep"}};
  ExecutionOrder order({0U, GraphUtilsEx::GetComputeGraph(*graph.get()), ep_options});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(0U, compile_context, graph_manager);
  std::mutex tmp_mutex;
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  ASSERT_NE(jit_executor, nullptr);

  TensorDesc td(Shape({2, 3, 3, 2}), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape({2, 3, 3, 2}));
  std::vector<gert::Tensor> gert_inputs;
  ASSERT_EQ(TensorTransUtils::Tensors2GertTensors(std::vector<Tensor>{Tensor(td)}, gert_inputs), SUCCESS);
  std::vector<GeTensor> ge_inputs;
  ASSERT_EQ(TensorTransUtils::GertTensors2GeTensors(gert_inputs, ge_inputs), SUCCESS);
  ExecutionPoint *ep = nullptr;
  ASSERT_EQ(order.FirstPoint(ge_inputs, ep), SUCCESS);
  ASSERT_NE(ep, nullptr);
  GuardedExecutionPoint *const gep = ep->FindOrCreateGuarded(gert_inputs);
  ASSERT_NE(gep, nullptr);
  uint32_t instance_id = 0U;
  ASSERT_EQ(jit_executor->CompileAndLoad(gert_inputs, gep, instance_id,
                                         gert_stub_.GetAclRuntimeStub().GetAllRtStreams().at(0), {}, 0U),
            SUCCESS);

  const std::map<std::string, std::string> *const actual_options =
      graph_manager.GetGraphOptions(gep->GetCompiledGraphId());
  ASSERT_NE(actual_options, nullptr);
  EXPECT_EQ(actual_options->count(OPTION_GRAPH_IO_MEM_ALLOC_MODE), 0U);
  EXPECT_EQ(actual_options->count(kDynamicDims), 0U);
  EXPECT_EQ(actual_options->count(DYNAMIC_NODE_TYPE), 0U);
  EXPECT_EQ(actual_options->count("ut.ep_only"), 0U);
  EXPECT_EQ(actual_options->at(OPTION_EXEC_DYNAMIC_EXECUTE_MODE), "dynamic_execute");
  EXPECT_EQ(actual_options->at(OPTION_EXEC_DATA_INPUTS_SHAPE_RANGE), "[-1,-1,-1,-1]");
  EXPECT_EQ(actual_options->at(SHAPE_GENERALIZED_BUILD_MODE), "shape_precise");
  EXPECT_EQ(ep->GetEpGraphOptions(), ep_options);

  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, compile_and_load_rejects_invalid_guard_before_loading) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  const uint32_t user_graph_id = 0U;
  auto graph = JitShareGraph::AllNormalNodes();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  const auto symbol = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  ASSERT_EQ(attr->AppendSymbolCheckInfo(sym::Eq(symbol, symbol + Symbol(1)), __FILE__, __LINE__), GRAPH_SUCCESS);
  GuardCodegen codegen;
  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  ASSERT_NE(jit_executor, nullptr);

  std::vector<int64_t> shape_dim = {3, 2, 9};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<Tensor> inputs{tensor};
  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  std::vector<GeTensor> ge_inputs;
  ASSERT_EQ(TensorTransUtils::GertTensors2GeTensors(gert_inputs, ge_inputs), SUCCESS);
  ExecutionPoint *ep = nullptr;
  ASSERT_EQ(order.FirstPoint(ge_inputs, ep), SUCCESS);
  ASSERT_NE(ep, nullptr);
  auto gep = ep->FindOrCreateGuarded(gert_inputs);
  ASSERT_NE(gep, nullptr);
  auto stream = gert_stub_.GetAclRuntimeStub().GetAllRtStreams().at(0);
  uint32_t instance_id = 0U;
  // 避免符号化重建 ShapeEnvAttr，保留上述错误 Guard 以覆盖编译后自检。
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=false", 1);
  const Status ret = jit_executor->CompileAndLoad(gert_inputs, gep, instance_id, stream, {}, 0);
  unsetenv("AUTOFUSE_FLAGS");
  EXPECT_NE(ret, SUCCESS);
  EXPECT_FALSE(gep->Match(gert_inputs));

  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, guard_hit_success_and_miss_success_when_input_graph_contain_add_node) {
  // 1 准备构造jit executor的入参
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::OneAddNode();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  // 3 构造jit executor
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);
  // 校验本次创建jit executor申请了1个stream，注册了1个device allocator
  auto &rts_stub = gert_stub_.GetAclRuntimeStub();
  EXPECT_EQ(rts_stub.GetAllRtStreams().size(), 1);  // required 1 stream
  auto stream = rts_stub.GetAllRtStreams().at(0);
  auto allocator = ExternalAllocatorManager::GetExternalAllocator(stream);
  EXPECT_NE(allocator, nullptr);  // required 1 allocator

  // 4 准备执行接口的入参并触发执行
  std::vector<int64_t> shape_dim = {2, 3, 3, 2};  // 第一次出发guard命中场景
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<Tensor> inputs{tensor, tensor};
  std::vector<Tensor> outputs;
  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    EXPECT_EQ(outputs.size(), 1);
    auto cur_dims = TensorTransUtils::GetDimsFromGertShape(outputs[0].GetStorageShape());
    EXPECT_EQ(cur_dims, shape_dim);
    return SUCCESS;
  };

  std::vector<gert::Tensor> gert_inputs;
  TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
  UserGraphExecution task(user_graph_id, gert_inputs, callback, 10086);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);
  EXPECT_TRUE(!jit_executor->IsUserGraphNeedRebuild());

  std::vector<int64_t> shape_dim2 = {2, 3, 3, 1};  // 第二次触发guard miss场景
  TensorDesc td2(Shape(shape_dim2), FORMAT_NCHW, DT_FLOAT);
  td2.SetOriginShape(Shape(shape_dim2));
  Tensor tensor2(td2);
  std::vector<Tensor> inputs_boardcast{tensor, tensor2};
  std::vector<gert::Tensor> gert_inputs_boardcast;
  TensorTransUtils::Tensors2GertTensors(inputs_boardcast, gert_inputs_boardcast);
  UserGraphExecution task_boardcast(user_graph_id, gert_inputs_boardcast, callback, 0);
  EXPECT_EQ(jit_executor->RunWithCallback(std::move(task_boardcast)), SUCCESS);
  // 5 清理本用例相关资源
  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, compile_guard_miss_marks_host_inputs_on_each_gep) {
  // 包含两次真实 GEP 与 Guard g++ 编译，CI 实测约 1.6s
  // slow_test_limit = 3000
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  const uint32_t user_graph_id = 0U;
  auto graph = JitShareGraph::OneAddNode();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  auto shape_env_attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(shape_env_attr, nullptr);
  ShapeEnvGuarder shape_env_guarder(shape_env_attr);
  const auto first_dim = shape_env_attr->CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  ASSERT_EQ(shape_env_attr->AppendSymbolCheckInfo(sym::Eq(first_dim, Symbol(2)), __FILE__, __LINE__), GRAPH_SUCCESS);
  GuardCodegen codegen;
  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), GRAPH_SUCCESS);
  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;
  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  ASSERT_NE(jit_executor, nullptr);

  std::vector<float> input_data_0(36, 0.0F);
  std::vector<float> input_data_1(36, 0.0F);
  std::vector<gert::Tensor> inputs(2);
  inputs[0] = {{{2, 3, 3, 2}, {2, 3, 3, 2}},
               {ge::FORMAT_ND, ge::FORMAT_ND, {}},
               gert::kOnHost,
               ge::DT_FLOAT,
               input_data_0.data()};
  inputs[1] = {{{2, 3, 3, 2}, {2, 3, 3, 2}},
               {ge::FORMAT_ND, ge::FORMAT_ND, {}},
               gert::kOnHost,
               ge::DT_FLOAT,
               input_data_1.data()};
  std::vector<GeTensor> ge_inputs;
  ASSERT_EQ(TensorTransUtils::GertTensors2GeTensors(inputs, ge_inputs), SUCCESS);
  ExecutionPoint *ep = nullptr;
  ASSERT_EQ(order.FirstPoint(ge_inputs, ep), SUCCESS);
  ASSERT_NE(ep, nullptr);

  UserGraphExecution task(user_graph_id, inputs, nullptr, 0);
  JitExecutor::GuardedExecutionInfo execution_info;
  {
    const EnvGuard autofuse_flag_guard("AUTOFUSE_FLAGS", "--enable_autofuse=false");
    ASSERT_EQ(jit_executor->GetOrCompileGuardedExecutionPoint(task, inputs, ep, jit_executor->stream_, execution_info),
              SUCCESS);
  }
  ASSERT_NE(execution_info.gep, nullptr);

  for (auto &tensor : inputs) {
    tensor.MutableOriginShape() = gert::Shape{10, 3, 3, 2};
    tensor.MutableStorageShape() = gert::Shape{10, 3, 3, 2};
  }
  ASSERT_TRUE(compute_graph->DeleteAttrsGroup<ShapeEnvAttr>());
  auto new_shape_env_attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(new_shape_env_attr, nullptr);
  ShapeEnvGuarder new_shape_env_guarder(new_shape_env_attr);
  const auto new_first_dim = new_shape_env_attr->CreateSymbol(10, MakeShared<InputShapeSource>(0, 0));
  ASSERT_EQ(new_shape_env_attr->AppendSymbolCheckInfo(sym::Eq(new_first_dim, Symbol(10)), __FILE__, __LINE__),
            GRAPH_SUCCESS);
  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), GRAPH_SUCCESS);
  UserGraphExecution new_task(user_graph_id, inputs, nullptr, 0);
  JitExecutor::GuardedExecutionInfo new_execution_info;
  {
    const EnvGuard autofuse_flag_guard("AUTOFUSE_FLAGS", "--enable_autofuse=false");
    ASSERT_EQ(jit_executor->GetOrCompileGuardedExecutionPoint(new_task, inputs, ep, jit_executor->stream_,
                                                              new_execution_info),
              SUCCESS);
  }
  ASSERT_NE(new_execution_info.gep, nullptr);
  EXPECT_NE(new_execution_info.gep, execution_info.gep);
  EXPECT_EQ(ep->GetSavedCacheNum(), 2U);

  const auto check_host_input_marks = [](const ComputeGraphPtr &compiled_graph) {
    ASSERT_NE(compiled_graph, nullptr);
    for (const auto &name : {"data0", "data1"}) {
      const auto data = compiled_graph->FindNode(name);
      ASSERT_NE(data, nullptr);
      bool is_host = false;
      ASSERT_TRUE(AttrUtils::GetBool(data->GetOpDesc(), ATTR_NAME_HOST_TENSOR_AS_MODEL_INPUT, is_host));
      EXPECT_TRUE(is_host);
    }
  };
  check_host_input_marks(execution_info.gep->GetGraph());
  check_host_input_marks(new_execution_info.gep->GetGraph());

  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, test_autofuse_flag_slice_schedule_open) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=true;--experimental_enable_jit_executor_v2=true", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, true);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, test_autofuse_flag_with_space_between_options) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=true; --experimental_enable_jit_executor_v2=true", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, true);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, test_autofuse_flag_with_error_option_name) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=true;--experimental_enable_jit_executor=true", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, false);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, test_autofuse_flag_with_error_option_value) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=1;--experimental_enable_jit_executor_v2=true", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, false);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, test_autofuse_flag_with_long_option) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=true;--experimental_enable_jit_executor_v23=true", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, false);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, test_autofuse_flag_with_slice_schedule_close) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=true;--experimental_enable_jit_executor_v2=false", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, false);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, test_autofuse_flag_with_autofuse_close) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=false;--experimental_enable_jit_executor_v2=true", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, false);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, test_autofuse_flag_with_not_set_slice_schedule) {
  mmSetEnv("AUTOFUSE_FLAGS", "--enable_autofuse=true", 1);
  const bool enable_slice_schedule = (ge::GetAutofuseFlagValue("--enable_autofuse") == "true") &&
                                     (ge::GetAutofuseFlagValue("--experimental_enable_jit_executor_v2") == "true");
  EXPECT_EQ(enable_slice_schedule, false);
  unsetenv("AUTOFUSE_FLAGS");
}

TEST_F(JitExecutorUT, multi_slice_multi_run_reshape_node) {
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::OneReshapeNode();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);

  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> input_data_2{2, 3, 3, 2};
  TensorDesc desc_2(Shape({4}), FORMAT_NCHW, DT_INT64);
  desc_2.SetOriginShape(Shape({4}));
  Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  std::vector<Tensor> inputs{tensor, input_tensor_2};

  const auto run_graph = [&]() {
    std::vector<gert::Tensor> gert_inputs;
    TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_EQ(status, SUCCESS);
      return SUCCESS;
    };
    UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
    EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);
  };
  for (int i = 0; i < 25; ++i) {
    run_graph();
  }
  for (int i = 0; i < 25; ++i) {
    run_graph();
  }

  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, multi_slice_multi_run_multi_input) {
  es::EsGraphBuilder es_graph("multi_input_multi_slice");
  auto d0 = es_graph.CreateInput(0, "d0", nullptr);
  auto d1 = es_graph.CreateInput(1, "d1", nullptr);
  auto d2 = es_graph.CreateInput(2, "d2", nullptr);
  auto d3 = es_graph.CreateInput(3, "d3", nullptr);
  auto d4 = es_graph.CreateInput(4, "d4", nullptr);
  auto d5 = es_graph.CreateInput(5, "d5", nullptr);
  auto d6 = es_graph.CreateInput(6, "d6", nullptr);
  auto d7 = es_graph.CreateInput(7, "d7", nullptr);
  auto s0 = es_graph.CreateInput(8, "s0", nullptr);
  auto s1 = es_graph.CreateInput(9, "s1", nullptr);
  auto s2 = es_graph.CreateInput(10, "s2", nullptr);
  auto s3 = es_graph.CreateInput(11, "s3", nullptr);
  d0.SetShape({-1, -1, -1, -1});
  d1.SetShape({-1, -1, -1, -1});
  d2.SetShape({-1, -1, -1, -1});
  d3.SetShape({-1, -1, -1, -1});
  d4.SetShape({-1, -1, -1, -1});
  d5.SetShape({-1, -1, -1, -1});
  d6.SetShape({-1, -1, -1, -1});
  d7.SetShape({-1, -1, -1, -1});
  s0.SetShape({-1});
  s1.SetShape({-1});
  s2.SetShape({-1});
  s3.SetShape({-1});

  auto add01 = es::Add(d0, d1);
  auto add23 = es::Add(d2, d3);
  auto add45 = es::Add(d4, d5);
  auto add_all = es::Add(es::Add(add01, add23), add45);
  auto relu0 = es::Relu(add_all);
  auto reshape0 = es::Reshape(relu0, s0, 4, 4);
  auto add_r0_d67 = es::Add(es::Add(reshape0, d6), d7);
  auto relu1 = es::Relu(add_r0_d67);
  auto reshape1 = es::Reshape(relu1, s1, 4, 4);
  auto relu2 = es::Relu(reshape1);
  auto reshape2 = es::Reshape(relu2, s2, 4, 4);
  auto relu3 = es::Relu(reshape2);
  auto reshape3 = es::Reshape(relu3, s3, 4, 4);
  auto relu_final = es::Relu(reshape3);
  es::EsGraphBuilder::SetOutput(relu_final, 0);
  es::EsGraphBuilder::SetOutput(relu0, 1);
  es::EsGraphBuilder::SetOutput(relu1, 2);
  auto graph = es_graph.BuildAndReset();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph.get());
  for (const auto &node : cg->GetAllNodes()) {
    if (node->GetType() == "Relu") {
      JitShareGraph::AddCompileResult(
          node, true,
          "{\"vars\": {\"srcFormat\": \"NCHW\", \"dstFormat\": \"NC1HWC0\", \"dType\": \"float16\", "
          "\"ub_size\": 126464, \"block_dim\": 32, \"input_size\": 0, \"hidden_size\": 0, \"group\": 1}}");
    }
  }

  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);

  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> shape_param = {2, 3, 3, 2};
  TensorDesc shape_td(Shape({4}), FORMAT_NCHW, DT_INT64);
  shape_td.SetOriginShape(Shape({4}));
  Tensor shape_tensor(shape_td);
  shape_tensor.SetData(reinterpret_cast<uint8_t *>(shape_param.data()), shape_param.size() * sizeof(int64_t));

  std::vector<Tensor> inputs;
  for (int i = 0; i < 8; ++i) {
    inputs.emplace_back(tensor);
  }
  for (int i = 0; i < 4; ++i) {
    inputs.emplace_back(shape_tensor);
  }

  for (int i = 0; i < 50; ++i) {
    std::vector<gert::Tensor> gert_inputs;
    TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
    const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
      EXPECT_EQ(status, SUCCESS);
      return SUCCESS;
    };
    UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
    EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);
  }

  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

/*
 * 需值符号化输入(reshape 的 shape 输入 data1)必须与编译时一致保留在 host 传入模型。断言：
 *   1. host 打标只写入实际参与编译的 GEP 图，不污染 EP 共享的 sliced graph；
 *   2. 第二次执行命中快路径，shape 输入(input[1])保留 host。
 */
TEST_F(JitExecutorUT, run_fast_path_keep_symbolize_input_on_host) {
  // 首次执行需真实编译，且本例需执行两遍(完整路径+快路径)；CI/ST 环境耗时超过默认 1000ms 阈值
  // slow_test_limit = 3000
  ModelExecutor model_executor;
  model_executor.Initialize({}, 0);
  GraphManager graph_manager;
  EXPECT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  UserGraphExecutionQueue task_queue;
  uint32_t user_graph_id = 0u;
  auto graph = JitShareGraph::OneReshapeNode();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());
  ExecutionOrder order({user_graph_id, compute_graph, {}, true});
  CompileContext compile_context(graph_manager);
  CompiledModelCache cmc(user_graph_id, compile_context, graph_manager);
  std::mutex tmp_mutex;

  auto jit_executor = JitExecutor::Create(graph_manager, task_queue, order, compile_context, cmc, tmp_mutex);
  EXPECT_NE(jit_executor, nullptr);

  std::vector<int64_t> shape_dim = {2, 3, 3, 2};
  TensorDesc td(Shape(shape_dim), FORMAT_NCHW, DT_FLOAT);
  td.SetOriginShape(Shape(shape_dim));
  Tensor tensor(td);
  std::vector<int64_t> input_data_2{2, 3, 3, 2};
  TensorDesc desc_2(Shape({4}), FORMAT_NCHW, DT_INT64);
  desc_2.SetOriginShape(Shape({4}));
  desc_2.SetPlacement(Placement::kPlacementHost);
  Tensor input_tensor_2{desc_2};
  input_tensor_2.SetData(reinterpret_cast<uint8_t *>(input_data_2.data()), input_data_2.size() * sizeof(int64_t));
  std::vector<Tensor> inputs{tensor, input_tensor_2};

  const RunAsyncCallbackV2 callback = [&](Status status, std::vector<gert::Tensor> &outputs) {
    EXPECT_EQ(status, SUCCESS);
    return SUCCESS;
  };
  const auto check_host_input_mark = [](const ComputeGraphPtr &graph, bool expected) {
    ASSERT_NE(graph, nullptr);
    const auto data = graph->FindNode("data1");
    ASSERT_NE(data, nullptr);
    bool is_host = false;
    const bool has_attr = AttrUtils::GetBool(data->GetOpDesc(), ATTR_NAME_HOST_TENSOR_AS_MODEL_INPUT, is_host);
    EXPECT_EQ(has_attr && is_host, expected);
  };

  // 第一次执行：完整路径，触发 GEP 编译
  {
    std::vector<gert::Tensor> gert_inputs;
    TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
    UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
    EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);
    auto *ep = order.GetFirstPoint();
    ASSERT_NE(ep, nullptr);
    const auto *gep = ep->FindGuarded(gert_inputs);
    ASSERT_NE(gep, nullptr);
    check_host_input_mark(gep->GetGraph(), true);
    check_host_input_mark(ep->GetSlicedGraph(), false);
  }
  // 第二次执行：同 shape 输入命中快路径
  gert_stub_.GetSlogStub().SetLevelDebug();
  gert_stub_.GetSlogStub().Clear();
  {
    std::vector<gert::Tensor> gert_inputs;
    TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs);
    UserGraphExecution task(user_graph_id, gert_inputs, callback, 0);
    EXPECT_EQ(jit_executor->RunWithCallback(std::move(task)), SUCCESS);
  }
  EXPECT_NE(gert_stub_.GetSlogStub().FindLog(DLOG_INFO, "fast path with callback"), -1);

  EXPECT_EQ(jit_executor->Finalize(), SUCCESS);
  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
}

TEST_F(JitExecutorUT, CompileContextLoadWithStreamSkipsModelRunStartWithoutAffectingDefaultLoadGraph) {
  ModelExecutor model_executor;
  ASSERT_EQ(model_executor.Initialize({}, 0), SUCCESS);
  GraphManager graph_manager;
  ASSERT_EQ(graph_manager.Initialize({}, &model_executor), SUCCESS);
  CompileContext compile_context(graph_manager);

  auto add_static_compiled_graph = [&graph_manager](GraphId graph_id, GraphNodePtr &graph_node) {
    auto compute_graph = MakeShared<ComputeGraph>("jit_load_stream_graph_" + std::to_string(graph_id));
    Graph graph = GraphUtilsEx::CreateGraphFromComputeGraph(compute_graph);
    ASSERT_EQ(graph_manager.AddGraph(graph_id, graph, {}, domi::GetContext()), SUCCESS);
    ASSERT_EQ(graph_manager.GetGraphNode(graph_id, graph_node), SUCCESS);
    ASSERT_NE(graph_node, nullptr);
    auto ge_root_model = MakeShared<GeRootModel>();
    ASSERT_EQ(ge_root_model->Initialize(compute_graph), SUCCESS);
    ge_root_model->SetCustomOpRegistry(CustomOpFactory::GetGlobalRegistryPtr());
    auto ge_model = MakeShared<GeModel>();
    ge_model->SetGraph(compute_graph);
    ge_model->SetModelTaskDef(MakeShared<domi::ModelTaskDef>());
    ge_root_model->SetSubgraphInstanceNameToModel(compute_graph->GetName(), ge_model);
    graph_node->SetGeRootModel(ge_root_model);
    graph_node->SetAsync(false);
  };
  int32_t user_stream_token = 0;
  // 1. CompileContext::Load 两个重载带非空 stream：设置 IsSpecificStream(true)，不启动 ge_davidmdlrun 线程
  GraphNodePtr jit_graph_node = nullptr;
  add_static_compiled_graph(9201U, jit_graph_node);
  ASSERT_EQ(compile_context.Load(9201U, {}, &user_stream_token), SUCCESS);
  EXPECT_TRUE(jit_graph_node->GetGeRootModel()->IsSpecificStream());
  EXPECT_FALSE(jit_graph_node->IsSpecificStream());
  auto jit_model = ModelManager::GetInstance().GetModel(jit_graph_node->GetGeRootModel()->GetModelId());
  ASSERT_NE(jit_model, nullptr);
  EXPECT_FALSE(jit_model->run_flg_);
  EXPECT_FALSE(jit_model->is_inner_model_stream_);
  GraphNodePtr const_load_graph_node = nullptr;
  add_static_compiled_graph(9202U, const_load_graph_node);
  ASSERT_EQ(compile_context.Load(9202U, &user_stream_token), SUCCESS);
  EXPECT_TRUE(const_load_graph_node->GetGeRootModel()->IsSpecificStream());
  // 2. 公开 GraphManager::LoadGraph 默认路径带非空 stream：保持原行为，仍启动模型运行线程以兼容 RunGraphAsync
  GraphNodePtr public_graph_node = nullptr;
  add_static_compiled_graph(9203U, public_graph_node);
  ASSERT_EQ(graph_manager.LoadGraph(9203U, {}, &user_stream_token), SUCCESS);
  EXPECT_FALSE(public_graph_node->GetGeRootModel()->IsSpecificStream());
  auto public_model = ModelManager::GetInstance().GetModel(public_graph_node->GetGeRootModel()->GetModelId());
  ASSERT_NE(public_model, nullptr);
  EXPECT_TRUE(public_model->run_flg_);

  EXPECT_EQ(graph_manager.Finalize(), SUCCESS);
  EXPECT_EQ(model_executor.Finalize(), SUCCESS);
}
