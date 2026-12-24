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
#include <algorithm>
#include <securec.h>

#include "aicpu_engine/engine/aicpu_engine.h"
#include "util/util.h"
#include "config/config_file.h"
#include "stub.h"

#include "common/sgt_slice_type.h"
#include "ge/ge_api_types.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/ge_context.h"
#include "graph/ge_local_context.h"
#include "graph/utils/op_desc_utils_ex.h"
#include "cpu_engine/common/kernel_builder/cpu_kernel_builder.h"
#include "aicpu_nodedef_wire_builder.h"
#include "graph/normal_graph/op_desc_impl.h"

using namespace aicpu;
using namespace ge;
using namespace std;

TEST(AicpuKernelBuilder, Initialize_SUCCESS) {
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(Initialize(options), SUCCESS);
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;

  GetOpsKernelBuilderObjs(opsKernelBuilders);
  ASSERT_NE(opsKernelBuilders["aicpu_ascend_builder"], nullptr);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->Initialize(options), SUCCESS);
}

TEST(AicpuKernelBuilder, CalcOpRunningParam_SUCCESS) {
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(Initialize(options), SUCCESS);
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);
  ASSERT_NE(opsKernelInfoStores["aicpu_ascend_kernel"], nullptr);
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->Initialize(options), SUCCESS);
  map<string, GraphOptimizerPtr> graphOptimizers;
  GetGraphOptimizerObjs(graphOptimizers);
  ASSERT_NE(graphOptimizers["aicpu_ascend_optimizer"], nullptr);
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->Initialize(options, nullptr), SUCCESS);
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  ASSERT_NE(opsKernelBuilders["aicpu_ascend_builder"], nullptr);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->Initialize(options), SUCCESS);

  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  AttrUtils::SetStr(opDescPtr, "resource", "RES_CHANNEL");
  vector<int64_t> tensorShape = {1, 1, 3, 1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x", tensor1);
  opDescPtr->AddInputDesc("y", tensor1);
  opDescPtr->AddOutputDesc("z", tensor1);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*(graphPtr->AddNode(opDescPtr))), SUCCESS);
  OpDescPtr opDescFwk = make_shared<OpDesc>("FrameOpCase", kFrameworkOp);
  AttrUtils::SetStr(opDescFwk, kOriginalType, "");
  opDescFwk->AddInputDesc("x", tensor1);
  opDescFwk->AddInputDesc("y", tensor1);
  opDescFwk->AddOutputDesc("z", tensor1);
  shared_ptr<ComputeGraph> graphPtrFwk = make_shared<ComputeGraph>("framework_op_graph");
  ASSERT_NE(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*(graphPtrFwk->AddNode(opDescFwk))), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->Finalize(), SUCCESS);
}

TEST(AicpuKernelBuilder, CalcOpRunningParamWithMaxFftsThreadSize_SUCCESS) {
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(Initialize(options), SUCCESS);
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);
  ASSERT_NE(opsKernelInfoStores["aicpu_ascend_kernel"], nullptr);
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->Initialize(options), SUCCESS);
  map<string, GraphOptimizerPtr> graphOptimizers;
  GetGraphOptimizerObjs(graphOptimizers);
  ASSERT_NE(graphOptimizers["aicpu_ascend_optimizer"], nullptr);
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->Initialize(options, nullptr), SUCCESS);
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  ASSERT_NE(opsKernelBuilders["aicpu_ascend_builder"], nullptr);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->Initialize(options), SUCCESS);

  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  AttrUtils::SetStr(opDescPtr, "resource", "RES_CHANNEL");
  vector<int64_t> tensorShape = {2, 2, 2};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x1", tensor1);
  opDescPtr->AddInputDesc("x2", tensor1);
  opDescPtr->AddOutputDesc("y", tensor1);
  opDescPtr->AddOutputDesc("z", tensor1);
  ffts::ThreadSliceMap thread_slice_map;
  thread_slice_map.thread_scope_id = 1;
  thread_slice_map.slice_instance_num = 2;
  thread_slice_map.thread_mode = true;  // ffts plus auto mode
  ffts::ThreadSliceMapPtr slice_ptr = make_shared<ffts::ThreadSliceMap>(thread_slice_map);
  slice_ptr->output_tensor_slice = {{{{0, 1}, {0, 2}, {0, 2}}, {{0, 2}, {0, 2}, {0, 2}}},
                                    {{{1, 2}, {0, 2}, {0, 2}}, {{1, 2}, {0, 2}, {0, 2}}}};
  slice_ptr->input_tensor_slice = {{{{0, 1}, {0, 2}, {0, 2}}}, {{{1, 2}, {0, 2}, {0, 2}}}};
  opDescPtr->SetExtAttr(kAttrNameSgtStruct, slice_ptr);
  AttrUtils::SetStr(opDescPtr, "opKernelLib", "AICPUKernel");
  AttrUtils::SetInt(opDescPtr, "_unknown_shape_type", 0);
  AttrUtils::SetInt(opDescPtr, kAttrNameThreadScopeId, 1);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_ffts_graph");
  Node *node = graphPtr->AddNode(opDescPtr).get();
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node), SUCCESS);

  int64_t output1_tensor_size = 0;
  AttrUtils::GetInt(opDescPtr->GetOutputDesc("y"), "_ffts_sub_task_tensor_size", output1_tensor_size);
  ASSERT_EQ(output1_tensor_size, 16);

  int64_t output2_tensor_size = 0;
  AttrUtils::GetInt(opDescPtr->GetOutputDesc("z"), "_ffts_sub_task_tensor_size", output2_tensor_size);
  ASSERT_EQ(output2_tensor_size, 32);
}

TEST(AicpuKernelBuilder, GenerateTask_SUCCESS) {
  map<string, GraphOptimizerPtr> graphOptimizers;
  GetGraphOptimizerObjs(graphOptimizers);
  ASSERT_NE(graphOptimizers["aicpu_ascend_optimizer"], nullptr);

  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  OpDescPtr opDescPtr = make_shared<OpDesc>("placeholder", "PlaceHolder");

  vector<int64_t> tensorShape = {1, 2, 3, 4};
  GeTensorDesc tensor1(GeShape(tensorShape), ge::FORMAT_NCHW, ge::DT_INT32);
  tensor1.SetOriginFormat(ge::FORMAT_NCHW);
  tensor1.SetOriginShape(GeShape(tensorShape));

  opDescPtr->AddOutputDesc("z", tensor1);
  auto node1 = graphPtr->AddNode(opDescPtr);
  OpDescPtr Op1DescPtr = make_shared<OpDesc>("FrameOpCase", kFrameworkOp);
  AttrUtils::SetStr(Op1DescPtr, kOriginalType, "Add");

  Op1DescPtr->AddOutputDesc("z", tensor1);
  auto node2 = graphPtr->AddNode(Op1DescPtr);

  node2->AddLinkFrom(node1);

  OpDescPtr Op2DescPtr = make_shared<OpDesc>("add2", "Add");

  Op2DescPtr->AddOutputDesc("z", tensor1);
  auto node3 = graphPtr->AddNode(Op2DescPtr);

  node3->AddLinkFrom(node2);
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->OptimizeFusedGraph(*(graphPtr.get())), SUCCESS);
  ge::OpDescUtilsEx::SetType(Op1DescPtr, kFrameworkOp);
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->Initialize(options), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node2), SUCCESS);
  RunContext context = CreateContext();
  vector<domi::TaskDef> tasks;
  ge::OpDescUtilsEx::SetType(Op1DescPtr, kFrameworkOp);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node2, context, tasks), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->UpdateTask(*node2, tasks), SUCCESS);
  DestroyContext(context);
  printf("end===================\n");
}

TEST(AicpuKernelBuilder, GenerateTask_SUCCESS_FFTS) {
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);

  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  vector<int64_t> tensorShape = {1, 1, 1, 1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x1", tensor1);
  opDescPtr->AddInputDesc("x2", tensor1);
  opDescPtr->AddOutputDesc("y", tensor1);
  ffts::ThreadSliceMap thread_slice_map;
  thread_slice_map.thread_scope_id = 1;
  thread_slice_map.slice_instance_num = 2;
  thread_slice_map.thread_mode = 0;
  ffts::ThreadSliceMapPtr slice_ptr = make_shared<ffts::ThreadSliceMap>(thread_slice_map);
  opDescPtr->SetExtAttr(kAttrNameSgtStruct, slice_ptr);
  AttrUtils::SetBool(opDescPtr, kAttrNameUnknownShape, true);
  AttrUtils::SetStr(opDescPtr, "opKernelLib", "AICPUKernel");
  AttrUtils::SetInt(opDescPtr, "_unknown_shape_type", 0);
  ge::AttrUtils::SetInt(opDescPtr, kAttrNameThreadScopeId, 1);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_ffts_graph");
  Node *node = graphPtr->AddNode(opDescPtr).get();
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node), SUCCESS);
  RunContext context = CreateContext();
  vector<domi::TaskDef> tasks;
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node, context, tasks), SUCCESS);
  slice_ptr->thread_mode = 1;
  slice_ptr->slice_instance_num = 1;
  slice_ptr->input_tensor_slice = {{{{0, 1}}, {{0, 1}}}};
  slice_ptr->output_tensor_slice = {{{{0, 1}}}};
  opDescPtr->SetExtAttr(kAttrNameSgtStruct, slice_ptr);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node, context, tasks), SUCCESS);
  DestroyContext(context);
  printf("ffts task end===================\n");
}

TEST(AicpuKernelBuilder, GenerateTask_FAIL_FFTS) {
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);

  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  vector<int64_t> tensorShape = {1, 1, 1, 1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x1", tensor1);
  opDescPtr->AddInputDesc("x2", tensor1);
  opDescPtr->AddOutputDesc("y", tensor1);
  opDescPtr->SetExtAttr(kAttrNameSgtStruct, nullptr);
  AttrUtils::SetStr(opDescPtr, "opKernelLib", "CUSTAICPUKernel");
  AttrUtils::SetInt(opDescPtr, "_unknown_shape_type", 0);
  ge::AttrUtils::SetInt(opDescPtr, kAttrNameThreadScopeId, 1);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_ffts_graph");
  Node *node = graphPtr->AddNode(opDescPtr).get();
  ASSERT_NE(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node), SUCCESS);
  RunContext context = CreateContext();
  vector<domi::TaskDef> tasks;
  ASSERT_NE(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node, context, tasks), SUCCESS);
  DestroyContext(context);
  printf("ffts task end===================\n");
}

TEST(AicpuKernelBuilder, GenerateTask_NOTILING_SUCCESS) {
  map<string, GraphOptimizerPtr> graphOptimizers;
  GetGraphOptimizerObjs(graphOptimizers);
  ASSERT_NE(graphOptimizers["aicpu_ascend_optimizer"], nullptr);

  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  OpDescPtr opDescPtr = make_shared<OpDesc>("placeholder", "PlaceHolder");

  vector<int64_t> tensorShape = {1, 2, 3, 4};
  GeTensorDesc tensor1(GeShape(tensorShape), ge::FORMAT_NCHW, ge::DT_INT32);
  tensor1.SetOriginFormat(ge::FORMAT_NCHW);
  tensor1.SetOriginShape(GeShape(tensorShape));
  (void)AttrUtils::SetBool(&tensor1, ATTR_NAME_TENSOR_NO_TILING_MEM_TYPE, true);

  opDescPtr->AddOutputDesc("z", tensor1);
  auto node1 = graphPtr->AddNode(opDescPtr);
  OpDescPtr Op1DescPtr = make_shared<OpDesc>("FrameOpCase", kFrameworkOp);
  AttrUtils::SetStr(Op1DescPtr, kOriginalType, "Add");

  Op1DescPtr->AddOutputDesc("z", tensor1);
  auto node2 = graphPtr->AddNode(Op1DescPtr);

  node2->AddLinkFrom(node1);

  OpDescPtr Op2DescPtr = make_shared<OpDesc>("add2", "Add");

  Op2DescPtr->AddOutputDesc("z", tensor1);
  auto node3 = graphPtr->AddNode(Op2DescPtr);

  node3->AddLinkFrom(node2);
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->OptimizeFusedGraph(*(graphPtr.get())), SUCCESS);
  ge::OpDescUtilsEx::SetType(Op1DescPtr, kFrameworkOp);
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->Initialize(options), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node2), SUCCESS);
  RunContext context = CreateContext();
  vector<domi::TaskDef> tasks;
  ge::OpDescUtilsEx::SetType(Op1DescPtr, kFrameworkOp);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node2, context, tasks), SUCCESS);
  DestroyContext(context);
  printf("end===================\n");
}

TEST(AicpuKernelBuilder, GenerateTask_UNKNOWSHAPE_SUCCESS) {
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  OpDescPtr opDescPtr = make_shared<OpDesc>("Test", "Test");
  vector<int64_t> tensorShape = {1, 1, 3, -1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x", tensor1);
  opDescPtr->AddInputDesc("y", tensor1);
  opDescPtr->AddOutputDesc("z", tensor1);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  Node *node = graphPtr->AddNode(opDescPtr).get();
  map<string, GraphOptimizerPtr> graphOptimizers;
  GetGraphOptimizerObjs(graphOptimizers);
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->Initialize(options, nullptr), SUCCESS);
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->OptimizeFusedGraph(*(graphPtr.get())), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node), SUCCESS);
  RunContext context = CreateContext();
  vector<domi::TaskDef> tasks;
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node, context, tasks), SUCCESS);
  DestroyContext(context);
}

TEST(AicpuKernelBuilder, GenerateTask_RANGESHAPE_SUCCESS) {
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  OpDescPtr opDescPtr = make_shared<OpDesc>("Test3", "Test3");
  OpDescPtr opDescPtr1 = make_shared<OpDesc>("Test3", "Test3");
  vector<int64_t> tensorShape = {1, 1, 3, -1};
  vector<pair<int64_t, int64_t>> range;
  for (auto i : tensorShape) {
    range.push_back(make_pair(1, i));
  }
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x", tensor1);
  opDescPtr1->AddInputDesc("x", tensor1);
  GeTensorDesc tensor2(GeShape({-1}), FORMAT_NCHW, DT_INT32);
  GeTensorDesc tensor3(GeShape({-1}), FORMAT_NCHW, DT_INT32);
  tensor2.SetShapeRange(range);
  opDescPtr->AddOutputDesc("z", tensor2);
  opDescPtr1->AddOutputDesc("z", tensor3);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  Node *node = graphPtr->AddNode(opDescPtr).get();
  map<string, GraphOptimizerPtr> graphOptimizers;
  GetGraphOptimizerObjs(graphOptimizers);
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->Initialize(options, nullptr), SUCCESS);
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->OptimizeFusedGraph(*(graphPtr.get())), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node), SUCCESS);
  RunContext context = CreateContext();
  vector<domi::TaskDef> tasks;
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node, context, tasks), SUCCESS);
  DestroyContext(context);
  Node *node1 = graphPtr->AddNode(opDescPtr1).get();
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->OptimizeFusedGraph(*(graphPtr.get())), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node1), SUCCESS);
  RunContext context1 = CreateContext();
  vector<domi::TaskDef> tasks1;
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node1, context1, tasks1), SUCCESS);
  DestroyContext(context1);
}

TEST(AicpuKernelBuilder, GenerateTask_Priority_SUCCESS) {
  map<string, GraphOptimizerPtr> graphOptimizers;
  GetGraphOptimizerObjs(graphOptimizers);
  ASSERT_NE(graphOptimizers["aicpu_ascend_optimizer"], nullptr);

  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  OpDescPtr opDescPtr = make_shared<OpDesc>("placeholder", "PlaceHolder");

  vector<int64_t> tensorShape = {1, 2, 3, 4};
  GeTensorDesc tensor1(GeShape(tensorShape), ge::FORMAT_NCHW, ge::DT_INT32);
  tensor1.SetOriginFormat(ge::FORMAT_NCHW);
  tensor1.SetOriginShape(GeShape(tensorShape));

  opDescPtr->AddOutputDesc("z", tensor1);
  auto node1 = graphPtr->AddNode(opDescPtr);
  OpDescPtr Op1DescPtr = make_shared<OpDesc>("FrameOpCase", kFrameworkOp);
  AttrUtils::SetStr(Op1DescPtr, kOriginalType, "Add");

  Op1DescPtr->AddOutputDesc("z", tensor1);
  auto node2 = graphPtr->AddNode(Op1DescPtr);
  node2->AddLinkFrom(node1);
  OpDescPtr Op2DescPtr = make_shared<OpDesc>("add2", "Add");

  Op2DescPtr->AddOutputDesc("z", tensor1);
  auto node3 = graphPtr->AddNode(Op2DescPtr);

  node3->AddLinkFrom(node2);
  ASSERT_EQ(graphOptimizers["aicpu_ascend_optimizer"]->OptimizeFusedGraph(*(graphPtr.get())), SUCCESS);
  ge::OpDescUtilsEx::SetType(Op1DescPtr, kFrameworkOp);
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  options["ge.exec.exclude_engines"] = "AiCore";
  ge::GetThreadLocalContext().SetGraphOption(options);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->Initialize(options), SUCCESS);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->CalcOpRunningParam(*node2), SUCCESS);
  RunContext context = CreateContext();
  vector<domi::TaskDef> tasks;
  ge::OpDescUtilsEx::SetType(Op1DescPtr, kFrameworkOp);
  ASSERT_EQ(opsKernelBuilders["aicpu_ascend_builder"]->GenerateTask(*node2, context, tasks), SUCCESS);
  DestroyContext(context);
  printf("end===================\n");
}

TEST(AicpuKernelBuilder, GenSingleOpRunTask_FAIL) {
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  auto nodePtr = graphPtr->AddNode(opDescPtr);
  vector<int64_t> tensorShape = {1, 1, 3, 1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x1", tensor1);
  opDescPtr->AddInputDesc("x2", tensor1);
  opDescPtr->AddOutputDesc("y", tensor1);
  nodePtr->Init();

  vector<int64_t> workspaceBase = {int64_t(457568634557)};
  opDescPtr->SetWorkspace(workspaceBase);
  opDescPtr->SetWorkspaceBytes({10000});
  vector<int64_t> inputOffset = {};
  vector<int64_t> outputOffset = {};
  inputOffset.push_back(568679);
  inputOffset.push_back(56868);
  outputOffset.push_back(457568);
  opDescPtr->SetInputOffset(inputOffset);
  opDescPtr->SetOutputOffset(outputOffset);

  STR_FWK_OP_KERNEL task;
  std::string task_info;
  ASSERT_NE(SUCCESS, opsKernelBuilders["aicpu_ascend_builder"]->GenSingleOpRunTask(nodePtr, task, task_info));
}

TEST(AicpuKernelBuilder, GenMemCopyTask_FAIL) {
  STR_FWK_OP_KERNEL task;
  map<string, OpsKernelBuilderPtr> opsKernelBuilders;
  GetOpsKernelBuilderObjs(opsKernelBuilders);
  std::string task_info;
  ASSERT_NE(SUCCESS, opsKernelBuilders["aicpu_ascend_builder"]->GenMemCopyTask(2, task, task_info));
}

TEST(AicpuKernelBuilder, Initialize_GetConfig_FAIL) {
  AicpuOpsKernelBuilder aicpuOpsKBuilder("TestEngine");
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_NE(aicpuOpsKBuilder.Initialize(options), SUCCESS);
}

TEST(AicpuKernelBuilder, Initialize_Null_Ptr_FAIL) {
  AicpuOpsKernelBuilder aicpuOpsKBuilder("DNN_VM_AICPU");
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_NE(aicpuOpsKBuilder.Initialize(options), SUCCESS);
}

TEST(AicpuKernelBuilder, Initialize_Split_FAIL) {
  AicpuOpsKernelBuilder aicpuOpsKBuilder("DNN_VM_AICPU_EMPTY");
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_NE(aicpuOpsKBuilder.Initialize(options), SUCCESS);
  printf("end===================\n");
}

namespace {
class AicpuNodeDefTlvTest : public testing::Test {};

TEST_F(AicpuNodeDefTlvTest, SelectsEncodingByOwnerGraphOmMode) {
  struct TestCase {
    const char *name;
    const char *om_mode;
    bool tlv;
  };
  const TestCase cases[] = {
      {"default", nullptr, false},   {"om", "om", false},  {"om2", "om2", true},
      {"unknown", "invalid", false}, {"empty", "", false},
  };
  for (const auto &item : cases) {
    SCOPED_TRACE(item.name);
    auto graph = std::make_shared<ComputeGraph>("partition_graph");
    if (item.om_mode != nullptr) {
      ASSERT_TRUE(AttrUtils::SetStr(*graph, ge::ATTR_NAME_OM_MODE, item.om_mode));
    }
    const auto op = std::make_shared<OpDesc>("add", "Add");
    const auto graph_node = graph->AddNode(op);
    ASSERT_NE(graph_node, nullptr);
    ASSERT_EQ(BuildAndInsertAicpuNodeDef(op, graph_node->GetOwnerComputeGraph()), SUCCESS);
    Buffer payload;
    ASSERT_TRUE(AttrUtils::GetZeroCopyBytes(op, kCustomizedOpDef, payload));
    EXPECT_EQ(IsAicpuTlvPayload(payload.GetData(), payload.GetSize(), kAicpuNodeDefWireMagic), item.tlv);
    if (item.tlv) {
      aicpu_trans::AicpuNodeDefTransport decoded;
      ASSERT_EQ(decoded.Deserialize(payload.GetData(), payload.GetSize()), aicpu_trans::AicpuTransStatus::kOk);
      EXPECT_EQ(decoded.GetNodeDef().GetOp(), "Add");
    } else {
      aicpuops::NodeDef decoded;
      ASSERT_TRUE(decoded.ParseFromArray(payload.GetData(), payload.GetSize()));
      EXPECT_EQ(decoded.op(), "Add");
    }
  }
}

TEST_F(AicpuNodeDefTlvTest, UsesPbWhenOwnerGraphIsMissing) {
  const auto op = std::make_shared<OpDesc>("add", "Add");
  ASSERT_EQ(BuildAndInsertAicpuNodeDef(op, nullptr), SUCCESS);
  Buffer payload;
  ASSERT_TRUE(AttrUtils::GetZeroCopyBytes(op, kCustomizedOpDef, payload));
  EXPECT_FALSE(IsAicpuTlvPayload(payload.GetData(), payload.GetSize(), kAicpuNodeDefWireMagic));
}

void BuildMetadataPayload(const OpDescPtr &op, const char *encoding, Buffer &payload) {
  const GeTensorDesc tensor(GeShape({2, 3}), FORMAT_ND, DT_INT32);
  ASSERT_EQ(op->AddInputDesc("x", tensor), GRAPH_SUCCESS);
  ASSERT_EQ(op->AddOutputDesc("y", tensor), GRAPH_SUCCESS);
  ASSERT_TRUE(AttrUtils::SetBool(op, "exclusive", false));
  ASSERT_TRUE(AttrUtils::SetListInt(op, "axes", {0, -1}));
  ASSERT_TRUE(AttrUtils::SetStr(op, "opKernelLib", kAicpuKernelInfoChoice));
  auto graph = std::make_shared<ComputeGraph>("partition_graph");
  ASSERT_TRUE(AttrUtils::SetStr(*graph, ge::ATTR_NAME_OM_MODE, std::string(encoding) == "tlv" ? "om2" : "om"));
  const auto node = graph->AddNode(op);
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(BuildAndInsertAicpuNodeDef(op, node->GetOwnerComputeGraph()), SUCCESS);
  ASSERT_TRUE(AttrUtils::GetZeroCopyBytes(op, kCustomizedOpDef, payload));
}

TEST_F(AicpuNodeDefTlvTest, PreservesPbNodeMetadata) {
  const auto op = std::make_shared<OpDesc>("cumsum", "Cumsum");
  Buffer payload;
  ASSERT_NO_FATAL_FAILURE(BuildMetadataPayload(op, "pb", payload));
  aicpuops::NodeDef decoded;
  ASSERT_TRUE(decoded.ParseFromArray(payload.GetData(), payload.GetSize()));
  ASSERT_EQ(decoded.inputs_size(), 1);
  ASSERT_EQ(decoded.outputs_size(), 1);
  EXPECT_EQ(decoded.inputs(0).name(), "x");
  EXPECT_EQ(decoded.inputs(0).tensor_type(), DT_INT32);
  ASSERT_EQ(decoded.inputs(0).tensor_shape().dim_size(), 2);
  EXPECT_EQ(decoded.inputs(0).tensor_shape().dim(0).size(), 2);
  EXPECT_EQ(decoded.inputs(0).tensor_shape().dim(1).size(), 3);
  EXPECT_EQ(decoded.attrs().at("exclusive").value_case(), aicpuops::AttrValue::kB);
  EXPECT_FALSE(decoded.attrs().at("exclusive").b());
  const auto &axes = decoded.attrs().at("axes").array();
  ASSERT_EQ(axes.i_size(), 2);
  EXPECT_EQ(axes.i(0), 0);
  EXPECT_EQ(axes.i(1), -1);
}

TEST_F(AicpuNodeDefTlvTest, PreservesTlvNodeMetadata) {
  const auto op = std::make_shared<OpDesc>("cumsum", "Cumsum");
  Buffer payload;
  ASSERT_NO_FATAL_FAILURE(BuildMetadataPayload(op, "tlv", payload));
  using Status = aicpu_trans::AicpuTransStatus;
  aicpu_trans::AicpuNodeDefTransport decoded;
  ASSERT_EQ(decoded.Deserialize(payload.GetData(), payload.GetSize()), Status::kOk);
  const auto &def = decoded.GetNodeDef();
  ASSERT_EQ(def.GetInputCount(), 1U);
  ASSERT_EQ(def.GetOutputCount(), 1U);
  const aicpu_trans::AicpuTransTensorInfo *desc = nullptr;
  ASSERT_EQ(def.GetInput(0, desc), Status::kOk);
  EXPECT_EQ(desc->GetName(), "x");
  EXPECT_EQ(desc->GetTensorType(), DT_INT32);
  EXPECT_EQ(desc->GetTensorShape().GetDims(), (std::vector<int64_t>{2, 3}));
  const aicpu_trans::AicpuTransAttrValueInfo *attr = nullptr;
  ASSERT_EQ(def.FindAttr("exclusive", attr), Status::kOk);
  EXPECT_TRUE(attr->HasB());
  EXPECT_FALSE(attr->GetB());
  ASSERT_EQ(def.FindAttr("axes", attr), Status::kOk);
  EXPECT_EQ(attr->GetArray().GetIList(), (std::vector<int64_t>{0, -1}));
}

TEST_F(AicpuNodeDefTlvTest, PacksPayloadVerbatim) {
  for (const bool tlv : {false, true}) {
    SCOPED_TRACE(tlv);
    const auto op = std::make_shared<OpDesc>("cumsum", "Cumsum");
    Buffer payload;
    ASSERT_NO_FATAL_FAILURE(BuildMetadataPayload(op, tlv ? "tlv" : "pb", payload));
    const auto graph = std::make_shared<ComputeGraph>("task_graph");
    ASSERT_TRUE(AttrUtils::SetInt(op, "_unknown_shape_type", DEPEND_IN_SHAPE));
    const auto node = graph->AddNode(op);
    ASSERT_NE(node, nullptr);
    // The task packer must not reselect a format after the NodeDef payload is built.
    CpuKernelBuilder builder;
    const RunContext run_context{};
    std::vector<domi::TaskDef> tasks;
    ASSERT_EQ(builder.GenerateTask(*node, run_context, tasks), SUCCESS);
    ASSERT_EQ(tasks.size(), 1U);
    const auto &kernel = tasks.front().kernel();
    const auto &args = kernel.args();
    EXPECT_EQ(kernel.args_size(), args.size());
    ASSERT_GE(args.size(), payload.GetSize() + sizeof(uint32_t));
    const auto offset = args.size() - payload.GetSize();
    uint32_t length = 0;
    ASSERT_EQ(memcpy_s(&length, sizeof(length), args.data() + offset - sizeof(length), sizeof(length)), EOK);
    ASSERT_EQ(length, payload.GetSize());
    const auto *actual = reinterpret_cast<const uint8_t *>(args.data() + offset);
    EXPECT_TRUE(std::equal(actual, actual + length, payload.GetData()));
  }
}

void BuildAndDecodeTlvAttrs(const OpDescPtr &op, aicpu_trans::AicpuNodeDefTransport &decoded) {
  auto graph = std::make_shared<ComputeGraph>("partition_graph");
  ASSERT_TRUE(AttrUtils::SetStr(*graph, ge::ATTR_NAME_OM_MODE, "om2"));
  const auto node = graph->AddNode(op);
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(BuildAndInsertAicpuNodeDef(op, node->GetOwnerComputeGraph()), SUCCESS);
  Buffer payload;
  ASSERT_TRUE(AttrUtils::GetZeroCopyBytes(op, kCustomizedOpDef, payload));
  ASSERT_EQ(decoded.Deserialize(payload.GetData(), payload.GetSize()), aicpu_trans::AicpuTransStatus::kOk);
}

TEST_F(AicpuNodeDefTlvTest, EncodesScalarAndTensorAttrs) {
  const auto op = std::make_shared<OpDesc>("attr_node", "Add");
  const GeTensorDesc desc(GeShape({0, 2}), FORMAT_ND, DT_INT32);
  ASSERT_TRUE(AttrUtils::SetInt(op, "int", -3));
  ASSERT_TRUE(AttrUtils::SetFloat(op, "float", 1.25F));
  ASSERT_TRUE(AttrUtils::SetStr(op, "empty", ""));
  ASSERT_TRUE(AttrUtils::SetDataType(op, "dtype", DT_INT32));
  ASSERT_TRUE(AttrUtils::SetTensor(op, "tensor", GeTensor(desc)));
  using Status = aicpu_trans::AicpuTransStatus;
  using Attr = aicpu_trans::AicpuTransAttrValueInfo;
  aicpu_trans::AicpuNodeDefTransport decoded;
  ASSERT_NO_FATAL_FAILURE(BuildAndDecodeTlvAttrs(op, decoded));
  const auto &node = decoded.GetNodeDef();
  const Attr *attr = nullptr;
  ASSERT_EQ(node.FindAttr("int", attr), Status::kOk);
  EXPECT_EQ(attr->GetI(), -3);
  ASSERT_EQ(node.FindAttr("float", attr), Status::kOk);
  EXPECT_FLOAT_EQ(attr->GetF(), 1.25F);
  ASSERT_EQ(node.FindAttr("empty", attr), Status::kOk);
  EXPECT_TRUE(attr->HasS());
  EXPECT_TRUE(attr->GetString().empty());
  ASSERT_EQ(node.FindAttr("dtype", attr), Status::kOk);
  EXPECT_EQ(attr->GetType(), DT_INT32);
  ASSERT_EQ(node.FindAttr("tensor", attr), Status::kOk);
  EXPECT_EQ(attr->GetTensor().GetTensorType(), DT_INT32);
  EXPECT_EQ(attr->GetTensor().GetTensorShape().GetDims(), (std::vector<int64_t>{0, 2}));
}

TEST_F(AicpuNodeDefTlvTest, EncodesListAttrs) {
  const auto op = std::make_shared<OpDesc>("attr_node", "Add");
  ASSERT_TRUE(AttrUtils::SetListFloat(op, "floats", {0.0F, -1.5F}));
  ASSERT_TRUE(AttrUtils::SetListStr(op, "strings", {"", "alpha"}));
  ASSERT_TRUE(AttrUtils::SetListDataType(op, "types", {DT_INT32, DT_FLOAT}));
  ASSERT_TRUE(AttrUtils::SetListListInt(op, "shapes", {{}, {0, 2}}));
  using Status = aicpu_trans::AicpuTransStatus;
  aicpu_trans::AicpuNodeDefTransport decoded;
  ASSERT_NO_FATAL_FAILURE(BuildAndDecodeTlvAttrs(op, decoded));
  const auto &node = decoded.GetNodeDef();
  const aicpu_trans::AicpuTransAttrValueInfo *attr = nullptr;
  ASSERT_EQ(node.FindAttr("floats", attr), Status::kOk);
  EXPECT_EQ(attr->GetArray().GetFList(), (std::vector<float>{0.0F, -1.5F}));
  ASSERT_EQ(node.FindAttr("strings", attr), Status::kOk);
  EXPECT_EQ(attr->GetArray().GetSList(), (std::vector<std::string>{"", "alpha"}));
  ASSERT_EQ(node.FindAttr("types", attr), Status::kOk);
  EXPECT_EQ(attr->GetArray().GetTypeList(), (std::vector<int32_t>{DT_INT32, DT_FLOAT}));
  ASSERT_EQ(node.FindAttr("shapes", attr), Status::kOk);
  ASSERT_EQ(attr->GetArray().GetShapeListCount(), 2U);
  const aicpu_trans::AicpuTransTensorShapeInfo *shape = nullptr;
  ASSERT_EQ(attr->GetArray().GetShapeList(0, shape), Status::kOk);
  EXPECT_TRUE(shape->GetDims().empty());
  ASSERT_EQ(attr->GetArray().GetShapeList(1, shape), Status::kOk);
  EXPECT_EQ(shape->GetDims(), (std::vector<int64_t>{0, 2}));
}

TEST_F(AicpuNodeDefTlvTest, HandlesUnconvertibleValues) {
  const auto op = std::make_shared<OpDesc>("attr_node", "Add");
  ASSERT_TRUE(AttrUtils::SetListListInt(op, "invalid_shapes", {{-1, 2}}));
  ASSERT_TRUE(AttrUtils::SetListBool(op, "unsupported", {true}));
  using Status = aicpu_trans::AicpuTransStatus;
  using Attr = aicpu_trans::AicpuTransAttrValueInfo;
  aicpu_trans::AicpuNodeDefTransport decoded;
  ASSERT_NO_FATAL_FAILURE(BuildAndDecodeTlvAttrs(op, decoded));
  const auto &node = decoded.GetNodeDef();
  const Attr *attr = nullptr;
  EXPECT_EQ(node.FindAttr("invalid_shapes", attr), Status::kInvalidParam);
  ASSERT_EQ(node.FindAttr("unsupported", attr), Status::kOk);
  EXPECT_EQ(attr->GetCase(), Attr::Case::kNone);
}

TEST_F(AicpuNodeDefTlvTest, PreservesMissingOptionalInputOnlyWhenPlaceholderIsEnabled) {
  for (const bool placeholder : {false, true}) {
    SCOPED_TRACE(placeholder);
    const auto op = std::make_shared<OpDesc>("optional_add", "Add");
    const GeTensorDesc input(GeShape({-1, 2}), FORMAT_ND, DT_INT32);
    const GeTensorDesc missing(GeShape(), FORMAT_RESERVED, DT_UNDEFINED);
    ASSERT_EQ(op->AddOptionalInputDesc("optional", missing), GRAPH_SUCCESS);
    ASSERT_EQ(op->AddInputDesc("x", input), GRAPH_SUCCESS);
    ASSERT_EQ(op->AddOutputDesc("y", input), GRAPH_SUCCESS);
    ASSERT_TRUE(AttrUtils::SetBool(op, kOptionalInputPlaceholder, placeholder));
    ASSERT_TRUE(AttrUtils::SetInt(op, "_unknown_shape_type", DEPEND_IN_SHAPE));
    auto graph = std::make_shared<ComputeGraph>("partition_graph");
    ASSERT_TRUE(AttrUtils::SetStr(*graph, ge::ATTR_NAME_OM_MODE, "om2"));
    const auto node = graph->AddNode(op);
    ASSERT_NE(node, nullptr);
    ASSERT_EQ(BuildAndInsertAicpuNodeDef(op, node->GetOwnerComputeGraph()), SUCCESS);
    Buffer bytes;
    ASSERT_TRUE(AttrUtils::GetZeroCopyBytes(op, kCustomizedOpDef, bytes));
    using Status = aicpu_trans::AicpuTransStatus;
    aicpu_trans::AicpuNodeDefTransport decoded;
    ASSERT_EQ(decoded.Deserialize(bytes.GetData(), bytes.GetSize()), Status::kOk);
    const auto &node_def = decoded.GetNodeDef();
    ASSERT_EQ(node_def.GetInputCount(), placeholder ? 2U : 1U);
    const aicpu_trans::AicpuTransTensorInfo *tensor = nullptr;
    if (placeholder) {
      ASSERT_EQ(node_def.GetInput(0, tensor), Status::kOk);
      EXPECT_TRUE(tensor->HasTensorShape());
      EXPECT_TRUE(tensor->GetTensorShape().GetDims().empty());
    }
    ASSERT_EQ(node_def.GetInput(placeholder ? 1U : 0U, tensor), Status::kOk);
    EXPECT_EQ(tensor->GetName(), "x");
    EXPECT_TRUE(tensor->GetTensorShape().GetUnknownRank());
    EXPECT_EQ(tensor->GetTensorShape().GetDims(), (std::vector<int64_t>{-1, 2}));
    ASSERT_EQ(node_def.GetOutput(0, tensor), Status::kOk);
    EXPECT_TRUE(tensor->GetTensorShape().GetUnknownRank());
  }
}

TEST_F(AicpuNodeDefTlvTest, RejectsNullOutputDescriptorBeforePublishingPayload) {
  const auto op = std::make_shared<OpDesc>("null_output", "Add");
  ASSERT_EQ(op->AddOutputDesc("y", GeTensorDesc(GeShape({2}), FORMAT_ND, DT_INT32)), GRAPH_SUCCESS);
  auto original = op->impl_->outputs_desc_.at(0);
  op->impl_->outputs_desc_.at(0).reset();
  auto graph = std::make_shared<ComputeGraph>("partition_graph");
  ASSERT_TRUE(AttrUtils::SetStr(*graph, ge::ATTR_NAME_OM_MODE, "om2"));
  const auto node = graph->AddNode(op);
  ASSERT_NE(node, nullptr);
  const auto ret = BuildAndInsertAicpuNodeDef(op, node->GetOwnerComputeGraph());
  op->impl_->outputs_desc_.at(0) = original;
  EXPECT_NE(ret, SUCCESS);
  Buffer payload;
  EXPECT_FALSE(AttrUtils::GetZeroCopyBytes(op, kCustomizedOpDef, payload));
}
}  // namespace
