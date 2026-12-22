/* Copyright (C) 2018. Huawei Technologies Co., Ltd. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the Apache License Version 2.0.You may not use this file except in compliance with the License.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * Apache License for more details at
 * http://www.apache.org/licenses/LICENSE-2.0
 */
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <mockcpp/mockcpp.hpp>
#include <mockcpp/ChainingMockHelper.h>
#include <gtest/gtest_pred_impl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <dlfcn.h>
#include <stdlib.h>
#include <time.h>
#include <utime.h>
#include <pthread.h>
#include <chrono>
#include <signal.h>
#include "graph/debug/ge_attr_define.h"
#include "assemble_json/te_json_utils.h"

#define private public
#define protected public
#include "graph/tuning_utils.h"
#include "graph/node.h"
#include "graph/op_desc.h"
#include "graph/debug/ge_attr_define.h"
#include "tensor_engine/fusion_api.h"
#include "compile/opcompiler_fusion_manager.h"
#include "compile/superkernel_task.h"
#include "fusion_api.h"
#include "python_adapter/python_api_call.h"
#include "python_adapter/py_wrapper.h"
#include "python_adapter/pyobj_assemble_utils.h"
#include "python_adapter/python_adapter_manager.h"
#include "common/fusion_common.h"
#include "common/common_utils.h"
#include "common/tbe_op_info_cache.h"
#include "common/te_config_info.h"
#include "common/te_file_utils.h"
#include "file_handle/te_file_handle.h"
#include "graph/ge_attr_value.h"
#include "graph/ge_tensor.h"
#include "graph/utils/tensor_utils.h"
#include "graph/node.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/graph_utils.h"
#include "graph/ge_context.h"
#include "graph/ge_local_context.h"
#include "register/op_check.h"
#include "te_fusion_base.h"
#include "common/util/error_manager/error_manager.h"
#include "compile/prebuild_manager.h"
#include "cache/te_cache_space_manager.h"
#include "cache/te_cache_manager.h"
#include "assemble_json/te_json_assemble.h"
#include "assemble_json/te_op_custom_utils.h"
#include "../stub/Python_stub.h"
#include "../stub/Python.h"
#include "common_stub.h"
#include "common/signal_manager.h"
#include "binary/fusion_binary_info.h"
#include "binary/binary_manager.h"
#include "binary/shape_generalization.h"
#include "base/registry/op_impl_space_registry_v2.h"
#include "exe_graph/lowering/exe_res_generation_ctx_builder.h"
#include "compile/superkernel_task.h"
#include "mmpa/mmpa_api.h"

namespace {  // 内部链接，避免与原 ST 文件的 helper 重复定义

using namespace std;
using namespace testing;
using namespace ge;
using namespace te;
using namespace te::fusion;

using PythonApiCallPtr = std::shared_ptr<te::fusion::PythonApiCall>;

const std::string session_name = "session_id";
const std::string kParamReused = "_param_reused";
const std::string kParamReusedRelation = "_param_reused_relation";

using OP_CHECK_FUNC = ge::graphStatus (*)(const ge::Operator &op, ge::AscendString &result);
using OP_CHECK_FUNC_V2 = ge::graphStatus (*)(const gert::OpCheckContext &context, ge::AscendString &result);
class TEST_TEFUSION_ST : public testing::Test {
 public:
  TEST_TEFUSION_ST() {}

 protected:
  virtual void SetUp() {}
  virtual void TearDown() {
    GlobalMockObject::verify();
    GlobalMockObject::reset();
  }

 protected:
};

}  // namespace

TEST(TeFusionUTest, CheckNodeList_ST) {
  // init
  vector<string> inputnameList;
  GeTensorDesc input_desc1;
  GeTensorDesc input_desc2;
  GeTensorDesc output_desc1;
  GeTensorDesc output_desc2;

  vector<GeTensorDesc> inputdescList;
  vector<GeTensorDesc> outputdescList;

  // first node
  inputnameList.clear();
  inputnameList.push_back("data");

  FillTensorDesc(input_desc1, {16, 16, 16, 16}, DT_FLOAT16);
  inputdescList.clear();

  FillTensorDesc(output_desc1, {16, 16, 16, 16}, DT_FLOAT16);
  outputdescList.clear();
  outputdescList.push_back(output_desc1);

  OpDescPtr relu_op =
      CreateOpDesc("relu", "Relu", 0, "RT_DEV_BINARY_MAGIC_ELF", 123, inputnameList, 1, inputdescList, outputdescList);
  OpDescPtr sqrt_op =
      CreateOpDesc("sqrt", "Sqrt", 1, "RT_DEV_BINARY_MAGIC_ELF", 123, inputnameList, 1, inputdescList, outputdescList);
  OpDescPtr round_op = CreateOpDesc("round", "Round", 2, "RT_DEV_BINARY_MAGIC_ELF", 123, inputnameList, 1,
                                    inputdescList, outputdescList);

  ComputeGraphPtr graph_ptr = std::make_shared<ComputeGraph>("test_graph");
  NodePtr relu_node_ptr = graph_ptr->AddNode(relu_op);
  NodePtr sqrt_node_ptr = graph_ptr->AddNode(sqrt_op);
  NodePtr round_node_ptr = graph_ptr->AddNode(sqrt_op);

  // add edge relation
  sqrt_node_ptr->AddLinkFrom(relu_node_ptr);
  round_node_ptr->AddLinkFrom(sqrt_node_ptr);

  std::vector<Node *> nodeList;
  nodeList.push_back(&(*relu_node_ptr));
  nodeList.push_back(&(*sqrt_node_ptr));
  nodeList.push_back(&(*round_node_ptr));

  CheckNodeInfo checkNodeInfo1;
  bool ret1 = GetCheckNodeInfo(relu_op, checkNodeInfo1);
  EXPECT_EQ(ret1, true);
  CheckNodeInfo checkNodeInfo2;
  bool ret2 = GetCheckNodeInfo(sqrt_op, checkNodeInfo2);
  EXPECT_EQ(ret2, true);

  bool ret3 = VerifyNodeInfo(checkNodeInfo1, checkNodeInfo2);
  EXPECT_EQ(ret3, true);
}

TEST(TeFusionUTest, UpdateOpModuleFromStaicToDynamicAndAddPrefix_ST) {
  string opModule4 = "/usr/local/Ascend/opp/op_impl/built-in/ai_core/tbe/impl/relu.py";
  TbeOpInfo tbeOpInfo("relu_op", opModule4, "Relu", "AICore");
  UpdateOpModuleFromStaicToDynamicAndAddPrefix(tbeOpInfo, opModule4);
  EXPECT_EQ(opModule4, "/usr/local/Ascend/opp/op_impl/built-in/ai_core/tbe/impl/relu.py");

  tbeOpInfo.SetDynamicImpl(true);
  UpdateOpModuleFromStaicToDynamicAndAddPrefix(tbeOpInfo, opModule4);
  EXPECT_EQ(opModule4, "/usr/local/Ascend/opp/op_impl/built-in/ai_core/tbe/impl/relu.dynamic.py");

  opModule4 = "/usr/local/Ascend/opp/op_impl/built-in/ai_core/tbe/impl/relu";
  tbeOpInfo.SetDynamicImpl(false);
  tbeOpInfo.SetIsUnknownShape(true);
  UpdateOpModuleFromStaicToDynamicAndAddPrefix(tbeOpInfo, opModule4);
  EXPECT_EQ(opModule4, "/usr/local/Ascend/opp/op_impl/built-in/ai_core/tbe/impl/dynamic/relu");
}

TEST(TeFusionUTest, ParseCheckResultFailed_01_ST) {
  bool res = false;
  PyObject temp;
  temp.func = "check_supported";
  temp.res = "isNotTuple";
  PyObject *resPtr = &temp;
  std::string opModule;
  te::CheckSupportedResult isSupport;
  std::string reason;
  PythonApiCallPtr pyApiCall = make_shared<te::fusion::PythonApiCall>();

  pyApiCall->ParseCheckResult(resPtr, opModule, isSupport, reason);
  EXPECT_EQ(isSupport, NOT_SUPPORTED);
  EXPECT_EQ(reason, "Null");
}

TEST(TeFusionUTest, ParseCheckResultFailed_02_ST) {
  bool res = false;
  PyObject temp;
  temp.func = "check_supported";
  temp.res = "parse_failed";
  PyObject *resPtr = &temp;
  std::string opModule;
  te::CheckSupportedResult isSupport;
  std::string reason;
  PythonApiCallPtr pyApiCall = make_shared<te::fusion::PythonApiCall>();

  pyApiCall->ParseCheckResult(resPtr, opModule, isSupport, reason);
  EXPECT_EQ(isSupport, NOT_SUPPORTED);
  EXPECT_EQ(reason, "Failed to Parse result from operator implementation");
}

TEST(TeFusionUTest, ParseCheckResultFailed_03_ST) {
  bool res = false;
  PyObject temp;
  temp.func = "check_supported";
  temp.res = "isTuple";
  PyObject *resPtr = &temp;
  std::string opModule;
  te::CheckSupportedResult isSupport;
  std::string reason;
  PythonApiCallPtr pyApiCall = make_shared<te::fusion::PythonApiCall>();

  pyApiCall->ParseCheckResult(resPtr, opModule, isSupport, reason);
  EXPECT_EQ(isSupport, PARTIALLY_SUPPORTED);
  EXPECT_EQ(reason, "Null");
}

TEST(TeFusionUTest, GenerateSocInfoJson5_ST) {
  OpDescPtr op = std::make_shared<ge::OpDesc>("TestOp", "TestOp");
  ComputeGraphPtr graphPtr = std::make_shared<ComputeGraph>("test");
  NodePtr node = graphPtr->AddNode(op);
  TbeOpInfoPtr opInfo = std::make_shared<TbeOpInfo>("TestOp", "", "TestOp", "");
  map<std::string, std::string> options;

  ge::AttrUtils::SetStr(node->GetOpDesc(), "_op_aicore_num", "5");
  ge::AttrUtils::SetStr(node->GetOpDesc(), "_op_vectorcore_num", "6");
  options["ge.aicoreNum"] = "5";
  opInfo->SetOptions(options);
  opInfo->SetNode(node);
  std::vector<ge::Node *> teGraphNode = {node.get()};
  nlohmann::json socInfoJson;
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("TestOp", opInfo);

  std::vector<ConstTbeOpInfoPtr> tbeOpInfoVec = {opInfo};
  te::fusion::TeJsonAssemble::GenerateSocInfoJson(tbeOpInfoVec, socInfoJson);

  EXPECT_EQ(socInfoJson["coreNum"], "5");
}

TEST(TeFusionUTest, TbeInit_UT_fail_ST) {
  TeFusionManager *pInstance = nullptr;

  std::map<std::string, std::string> options;
  pInstance = TeFusionManager::GetInstance();
}

TEST(TEFUSION, SerialInit_UT_fail_ST) {
  TeFusionManager *pInstance = nullptr;
  std::map<std::string, std::string> options;
  pInstance = TeFusionManager::GetInstance();
  EXPECT_NE(pInstance, nullptr);

  GlobalMockObject::verify();
}

TEST(TeFusionUTest, TbeInitWithResourceCtrl_ST) {
  TeFusionManager *pInstance = nullptr;
  std::map<std::string, std::string> options;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(".");
  char *resCtrl = "MIN_COMPILE_RESOURCE_USAGE_CTRL=ub_fusion, coretype_check, op_compile, op_com";
  putenv(resCtrl);
  pInstance = TeFusionManager::GetInstance();
  resCtrl = "";
  putenv(resCtrl);
}

TEST(TeFusionUTest, PrebuildOpGenPyOptionFail_UT_ST) {
  // 1. create params
  std::vector<Node *> nodeList;

  // init
  vector<string> inputnameList;
  GeTensorDesc input_desc1;
  GeTensorDesc input_desc2;
  GeTensorDesc output_desc1;
  GeTensorDesc output_desc2;
  vector<GeTensorDesc> inputdescList;
  vector<GeTensorDesc> outputdescList;

  // State1: wrong node, mul-output
  // create node
  inputnameList.clear();
  inputnameList.push_back("data_0");
  inputnameList.push_back("data_0:1");

  FillTensorDesc(input_desc1, {16, 16}, DT_FLOAT16);
  FillTensorDesc(input_desc2, {16, 16}, DT_FLOAT16);
  inputdescList.clear();
  inputdescList.push_back(input_desc1);
  inputdescList.push_back(input_desc2);

  FillTensorDesc(output_desc1, {16, 16}, DT_FLOAT16);
  FillTensorDesc(output_desc2, {16, 16}, DT_FLOAT16);
  outputdescList.clear();
  outputdescList.push_back(output_desc1);
  outputdescList.push_back(output_desc2);
  // 2. call funcs
  bool finalRes = true;
  std::map<std::string, std::string> options;
  std::string ddkver_key = "DDK_version";
  std::string ddkVer = "1.1.T6.B720";
  std::string opName = "reducenode";
  std::string opModule = "te_fusion.fusion_manager";
  std::string opType = "ReduceSum";
  std::string coreType = "AIcoreEngine";

  OpDescPtr opdesc1;
  opdesc1 =
      CreateOpDesc(opName, opType, 0, "RT_DEV_BINARY_MAGIC_ELF", 1, inputnameList, 2, inputdescList, outputdescList);

  ComputeGraphPtr graphPtr1 = std::make_shared<ComputeGraph>("3");
  NodePtr nodePoint1 = graphPtr1->AddNode(opdesc1);

  nodeList.push_back(nodePoint1.get());

  TbeOpInfo opinfo(session_name + "_" + opName, opModule, opType, coreType);
  TbeOpInfoPtr opInfoPtr = std::make_shared<TbeOpInfo>(opinfo);

  std::vector<int64_t> shape;
  shape.push_back(4);
  shape.push_back(4);
  shape.push_back(4);
  shape.push_back(4);
  TbeOpTensor tensorop("test1", shape, "float16", "ND", ATTR_SHAPE_LIST);
  std::vector<TbeOpTensor> tensors;
  tensors.push_back(tensorop);
  TbeOpParam opinput1(TT_REQ, tensors);
  TbeOpTensor tensorop2("test2", shape, "float16", "ND", ATTR_SHAPE_LIST);
  std::vector<TbeOpTensor> tensors2;
  tensors2.push_back(tensorop2);
  TbeOpParam opinput2(TT_OPT, tensors2);
  // set null tensor for op
  std::vector<TbeOpTensor> tensors3;
  TbeOpParam opinput3(TT_OPT, tensors3);

  opInfoPtr->AddInput(opinput1);
  opInfoPtr->AddInput(opinput2);
  opInfoPtr->AddInput(opinput3);

  options[ddkver_key] = ddkVer;
  ge::GetThreadLocalContext().graph_options_["ge.debugDir"] = "111111";
  (void)opInfoPtr->SetOptions(options);
  opInfoPtr->SetNode(nodePoint1);

  // call single op
  finalRes &= PreBuildTbeOp(*opInfoPtr, 0, 0);

  EXPECT_EQ(finalRes, false);
}

TEST(TeFusionUTest, PrebuildAndBuildOpForRL_UT_ST) {
  // 1. create params
  std::vector<Node *> nodeList;

  // init
  vector<string> inputnameList;
  GeTensorDesc input_desc1;
  GeTensorDesc input_desc2;
  GeTensorDesc output_desc1;
  GeTensorDesc output_desc2;
  vector<GeTensorDesc> inputdescList;
  vector<GeTensorDesc> outputdescList;

  // State1: wrong node, mul-output
  // create node
  inputnameList.clear();
  inputnameList.push_back("data_0");
  inputnameList.push_back("data_0:1");

  FillTensorDesc(input_desc1, {16, 16}, DT_FLOAT16);
  FillTensorDesc(input_desc2, {16, 16}, DT_FLOAT16);
  inputdescList.clear();
  inputdescList.push_back(input_desc1);
  inputdescList.push_back(input_desc2);

  FillTensorDesc(output_desc1, {16, 16}, DT_FLOAT16);
  FillTensorDesc(output_desc2, {16, 16}, DT_FLOAT16);
  outputdescList.clear();
  outputdescList.push_back(output_desc1);
  outputdescList.push_back(output_desc2);
  // 2. call funcs
  bool finalRes = true;
  std::map<std::string, std::string> options;
  std::string ddkver_key = "DDK_version";
  std::string ddkVer = "1.1.T6.B720";
  std::string opName = "reducenode";
  std::string opModule = "te_fusion.fusion_manager";
  std::string opType = "ReduceSum";
  std::string coreType = "AIcoreEngine";

  OpDescPtr opdesc1;
  opdesc1 =
      CreateOpDesc(opName, opType, 0, "RT_DEV_BINARY_MAGIC_ELF", 1, inputnameList, 2, inputdescList, outputdescList);

  ComputeGraphPtr graphPtr1 = std::make_shared<ComputeGraph>("3");
  NodePtr nodePoint1 = graphPtr1->AddNode(opdesc1);

  nodeList.push_back(nodePoint1.get());

  TbeOpInfo opinfo(session_name + "_" + opName, opModule, opType, coreType);
  TbeOpInfoPtr opInfoPtr = std::make_shared<TbeOpInfo>(opinfo);

  OpDescPtr data1 = std::make_shared<ge::OpDesc>("Data1", "Data");
  OpDescPtr data2 = std::make_shared<ge::OpDesc>("Data2", "Data");
  data1->AddOutputDesc(output_desc1);
  data2->AddOutputDesc(output_desc2);
  OpDescPtr out = std::make_shared<ge::OpDesc>("output1", "Netoutput");
  out->AddInputDesc(output_desc1);
  NodePtr data_node1 = graphPtr1->AddNode(data1);
  NodePtr data_node2 = graphPtr1->AddNode(data2);
  NodePtr out_node = graphPtr1->AddNode(out);

  ge::GraphUtils::AddEdge(data_node1->GetOutDataAnchor(0), nodePoint1->GetInDataAnchor(0));
  ge::GraphUtils::AddEdge(data_node2->GetOutDataAnchor(0), nodePoint1->GetInDataAnchor(1));
  ge::GraphUtils::AddEdge(nodePoint1->GetOutDataAnchor(0), out_node->GetInDataAnchor(0));

  std::vector<int64_t> shape;
  shape.push_back(4);
  shape.push_back(4);
  shape.push_back(4);
  shape.push_back(4);
  TbeOpTensor tensorop("test1", shape, "float16", "ND", ATTR_SHAPE_LIST);
  std::vector<TbeOpTensor> tensors;
  tensors.push_back(tensorop);
  TbeOpParam opinput1(TT_REQ, tensors);
  TbeOpTensor tensorop2("test2", shape, "float16", "ND", ATTR_SHAPE_LIST);
  std::vector<TbeOpTensor> tensors2;
  tensors2.push_back(tensorop2);
  TbeOpParam opinput2(TT_OPT, tensors2);
  // set null tensor for op
  std::vector<TbeOpTensor> tensors3;
  TbeOpParam opinput3(TT_OPT, tensors3);

  opInfoPtr->AddInput(opinput1);
  opInfoPtr->AddInput(opinput2);
  opInfoPtr->AddInput(opinput3);

  options[ddkver_key] = ddkVer;
  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  ge::GetThreadLocalContext().graph_options_["ge.debugDir"] = currentFilePath;
  options.emplace(std::make_pair("ge.opDebugLevel", "3"));
  options.emplace(std::make_pair("device_id", "3"));
  options.emplace(std::make_pair("op_precision_mode_str", "hell,ReduceSum:ad:,oqq,u"));
  (void)opInfoPtr->SetOptions(options);
  opInfoPtr->SetNode(nodePoint1);
  opInfoPtr->SetUBSpaceSize(32768);

  te::fusion::HandleManager::Instance().TE_PyObject_CallMethod_SizeT = PyObject_CallMethod_Stub_ForRL;

  std::vector<ge::NodePtr> empty;
  // call fusion op
  OpBuildResCode resCode;

  // TuneProc
  // create node
  OpDescPtr opdesc2;
  opdesc2 =
      CreateOpDesc(opName, opType, 0, "RT_DEV_BINARY_MAGIC_ELF", 1, inputnameList, 2, inputdescList, outputdescList);

  ComputeGraphPtr graphPtr2 = std::make_shared<ComputeGraph>("4");
  NodePtr nodePoint2 = graphPtr2->AddNode(opdesc2);
  (void)ge::AttrUtils::SetStr(opdesc2, "_pattern",
                              "Conv2d_backprop_input");  //   for GetDxDreluNode

  MOCKER_CPP(&te::fusion::GetOpInputKeyName, bool (*)(const ge::Node *, std::vector<std::string> &))
      .stubs()
      .will(invoke(GetOpInputKeyName_stub));

  resCode = TeFusion(nodeList, opdesc1, empty, 0, 0, "strage");  // GetPreNodePtr

  resCode = TeFusion(nodeList, opdesc1, empty, 0, 0, "");  // TuneProc RL_TUNE RLTuneFusionOp

  GlobalMockObject::verify();
}

TEST(TeFusionUTest, BuildOpFail_Parma_UB_Fusion_UT_ST) {
  // 1. create params
  std::vector<Node *> nodeList;

  // init
  vector<string> inputnameList;
  GeTensorDesc input_desc1;
  GeTensorDesc input_desc2;
  GeTensorDesc output_desc1;
  GeTensorDesc output_desc2;
  vector<GeTensorDesc> inputdescList;
  vector<GeTensorDesc> outputdescList;

  // State1: wrong node, mul-output
  // create node
  inputnameList.clear();
  inputnameList.push_back("data_0");
  inputnameList.push_back("data_0:1");

  FillTensorDesc(input_desc1, {16, 16}, DT_FLOAT16);
  FillTensorDesc(input_desc2, {16, 16}, DT_FLOAT16);
  inputdescList.clear();
  inputdescList.push_back(input_desc1);
  inputdescList.push_back(input_desc2);

  FillTensorDesc(output_desc1, {16, 16}, DT_FLOAT16);
  FillTensorDesc(output_desc2, {16, 16}, DT_FLOAT16);
  outputdescList.clear();
  outputdescList.push_back(output_desc1);
  outputdescList.push_back(output_desc2);
  // 2. call funcs
  bool finalRes = true;
  std::map<std::string, std::string> options;
  std::string ddkver_key = "DDK_version";
  std::string ddkVer = "1.1.T6.B720";
  std::string opName = "reducenode";
  std::string opModule = "te_fusion.fusion_manager";
  std::string opType = "ReduceSum";
  std::string coreType = "AIcoreEngine";

  OpDescPtr opdesc1;
  opdesc1 =
      CreateOpDesc(opName, opType, 0, "RT_DEV_BINARY_MAGIC_ELF", 1, inputnameList, 2, inputdescList, outputdescList);

  ComputeGraphPtr graphPtr1 = std::make_shared<ComputeGraph>("3");
  NodePtr nodePoint1 = graphPtr1->AddNode(opdesc1);

  nodeList.push_back(nodePoint1.get());

  TbeOpInfo opinfo(session_name + "_" + opName, opModule, opType, coreType);
  TbeOpInfoPtr opInfoPtr = std::make_shared<TbeOpInfo>(opinfo);

  std::vector<int64_t> shape;
  shape.push_back(4);
  shape.push_back(4);
  shape.push_back(4);
  shape.push_back(4);
  TbeOpTensor tensorop("test1", shape, "float16", "ND", ATTR_SHAPE_LIST);
  tensorop.SetAddrType(0x1U << 15U);
  std::vector<TbeOpTensor> tensors;
  tensors.push_back(tensorop);
  TbeOpParam opinput1(TT_REQ, tensors);
  TbeOpTensor tensorop2("test2", shape, "float16", "ND", ATTR_SHAPE_LIST);
  tensorop2.SetAddrType(RT_MEMORY_HBM);
  tensorop2.SetAddrType(RT_MEMORY_L1);
  tensorop2.SetAddrType(RT_MEMORY_L2);
  tensorop2.SetAddrType(0);
  tensorop2.SetAddrType(0x1U << 15U);
  std::vector<TbeOpTensor> tensors2;
  tensors2.push_back(tensorop2);
  TbeOpParam opinput2(TT_OPT, tensors2);
  // set null tensor for op
  std::vector<TbeOpTensor> tensors3;
  TbeOpParam opinput3(TT_OPT, tensors3);

  opInfoPtr->AddInput(opinput1);
  opInfoPtr->AddInput(opinput2);
  opInfoPtr->AddInput(opinput3);

  options[ddkver_key] = ddkVer;
  (void)opInfoPtr->SetOptions(options);
  opInfoPtr->SetNode(nodePoint1);
  opInfoPtr->SetUBSpaceSize(32768);

  te::fusion::HandleManager::Instance().TE_PyObject_CallMethod_SizeT = PyObject_CallMethod_PreBuild_Fail_Stub;

  // call single op
  finalRes &= PreBuildTbeOp(*opInfoPtr, 0, 0);

  EXPECT_EQ(finalRes, false);

  // call single op
  OpBuildResCode resCode;
  std::vector<ge::NodePtr> empty;

  std::vector<std::string> original_names;
  original_names.push_back("matmul");
  original_names.push_back("matmul1");
  (void)ge::AttrUtils::SetListStr(opdesc1, ge::ATTR_NAME_DATA_DUMP_ORIGIN_OP_NAMES, original_names);

  resCode = TeFusion(nodeList, opdesc1, empty, 0, 0, "");  // RLTuneSingleOp fail GetNodeListStr

  EXPECT_EQ(resCode, OP_BUILD_FAIL);
  EXPECT_EQ(opinfo == *opInfoPtr, false);

  te::fusion::HandleManager::Instance().TE_PyObject_CallMethod_SizeT = PyObject_CallMethod_Stub;
}

TEST(TeFusionUTest, GetUniqueJsonStr_UT_ST) {
  nlohmann::json jsonData;
  std::string uniqueJson;
  jsonData["fusion_op_name"] = "";
  jsonData["scope_id"] = "";
  jsonData["graph_name"] = "";
  jsonData["is_dynamic_impl"] = "";
  nlohmann::json device_id;
  device_id["deviceId"] = 1;
  jsonData["SocInfo"] = device_id;
  te::fusion::TeJsonAssemble::GetUniqueJsonStr(jsonData, uniqueJson);
}

TEST(TeFusionUTest, IsFilePathValid_001_ST) {
  std::string path = "";
  int res = IsFilePathValid(path);
  EXPECT_EQ(res, 0);
  path = "./test/";
  res = IsFilePathValid(path);
  EXPECT_EQ(res, 1);
}

TEST(TeFusionUTest, DirPath_001_ST) {
  std::string path = "";
  std::string realPath;
  std::string res = DirPath(path);
  EXPECT_EQ(res, "");
  path = "./test/test.json";
  res = DirPath(path);
  EXPECT_EQ(res, "./test");
}

TEST(TeFusionUTest, Get_String_dict_Py_obj_ST) {
  std::map<std::string, std::string> implMode;
  implMode.emplace(std::make_pair("AvgPoolV2", "high_performance"));
  PythonApiCallPtr pyApiCall = make_shared<te::fusion::PythonApiCall>();
  PyObject *pyImplMode = pyApiCall->GetStrDictPyObj(implMode);
  EXPECT_TRUE(pyImplMode != nullptr);
}

TEST(TeFusionUTest, FcntlLockFileUt_ST) {
  (void)TeFileUtils::FcntlLockFileSet(-1, F_UNLCK, 0);  // F_UNLCK fail
  (void)TeFileUtils::FcntlLockFileSet(-1, F_RDLCK, 0);  // F_RDLCK fail
  (void)TeFileUtils::IsFileFcntlLock(-1);               // F_GETLCK fail

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  std::string filePath = currentFilePath + "/test.txt";

  FILE *fp = fopen(filePath.c_str(), "a+");
  (void)TeFileUtils::IsFileFcntlLock(fileno(fp));

  bool res = TeFileUtils::FcntlLockFileSet(fileno(fp), F_RDLCK, 0);
  EXPECT_EQ(res, true);
  res = TeFileUtils::IsFileFcntlLock(fileno(fp));
  EXPECT_EQ(res, false);  // locked process get lock will return unlock

  TeFileUtils::FcntlLockFileSet(fileno(fp), F_UNLCK, 0);

  fclose(fp);
  te::fusion::TeFileUtils::DeleteFile(filePath);
}

TEST(TeFusionUTest, InputsDescToJsonProcess_dynamicInput_Ut_ST) {
  OpDescPtr op = std::make_shared<ge::OpDesc>("TestOp", "TestOp");
  ComputeGraphPtr graphPtr = std::make_shared<ComputeGraph>("test");
  NodePtr node = graphPtr->AddNode(op);
  std::string keyStr = "_pattern";
  ge::AttrUtils::SetStr(node->GetOpDesc(), keyStr, "x");

  TbeOpParam input1 = TbeOpParam();
  std::vector<int64_t> shape;
  TbeOpTensor tensor1 = TbeOpTensor("tensor1", shape, "float16", "ND", ATTR_SHAPE_LIST);
  input1.SetTensor(tensor1);
  TbeOpInfoPtr opInfo = std::make_shared<TbeOpInfo>("TestOp", "", "TestOp", "");
  input1.SetType(static_cast<te::TensorType>(2));  // TT_DYM
  opInfo->AddInput(input1);
  TbeOpParam input2 = TbeOpParam();
  input2.SetTensor(tensor1);
  TbeOpTensor tensor2 = TbeOpTensor("tensor2", shape, "float16", "NCHW", ATTR_SHAPE_LIST);
  input2.SetTensor(tensor2);
  TbeOpTensor tensor3 = TbeOpTensor("tensor3", shape, "float16", "NHWC", ATTR_SHAPE_LIST);
  input2.SetTensor(tensor3);
  input2.SetType(static_cast<te::TensorType>(2));  // TT_DYM
  opInfo->AddInput(input2);
  TbeOpParam input3 = TbeOpParam();
  input3.SetTensor(tensor1);
  input3.SetType(static_cast<te::TensorType>(2));  // TT_DYM
  opInfo->AddInput(input3);

  ge::Node *teGraphNode = node.get();
  std::unordered_set<ge::Node *> allNodes;
  allNodes.emplace(teGraphNode);
  std::vector<TbeOpParam> inputs;
  opInfo->GetInputs(inputs);
  uint32_t inputSize = 3;
  std::string keyName = "testkeyname";
  std::vector<std::string> inputNameList;
  inputNameList.push_back("inputNameList1");
  inputNameList.push_back("inputNameList2");
  inputNameList.push_back("inputNameList3");
  std::map<int, int> inputOrder;
  inputOrder.insert(pair<int, int>(0, 1));
  inputOrder.insert(pair<int, int>(1, 1));
  inputOrder.insert(pair<int, int>(2, 1));
  nlohmann::json jsonStr;
  std::map<string, int> allInputNames;

  // test dyn_order[iter->second] += 1;
  InputDescJsonParam inputs_json_param(keyName, teGraphNode);
  inputs_json_param.inputs = inputs;
  inputs_json_param.inputSize = inputSize;
  inputs_json_param.inputNameList = inputNameList;
  inputs_json_param.inputOrder = inputOrder;
  inputs_json_param.inputsLinkKeyList = inputNameList;
  bool res = TeJsonAssemble::InputsDescToJsonProcess(allNodes, inputs_json_param, jsonStr, allInputNames);
  EXPECT_EQ(res, true);
  // check jsonStr dyn_order[1] is 2 jsonStr include tensor[0] tensor[1] tensor[2] inputDescJson["dyn_index"]=1
  if (!jsonStr.is_array() || jsonStr.size() != 3) {
    EXPECT_EQ(false, true);
  }
  int index = 0;
  for (auto it = jsonStr.begin(); it != jsonStr.end(); ++it) {
    json inputDesc = *it;
    if (index == 0) {
      EXPECT_EQ(inputDesc["format"], "ND");
      EXPECT_EQ(inputDesc["name"], "inputNameList1");
    }
    if (index == 1) {
      EXPECT_EQ(inputDesc["format"], "NCHW");
      EXPECT_EQ(inputDesc["name"], "inputNameList2");
    }
    if (index == 2) {
      EXPECT_EQ(inputDesc["format"], "NHWC");
      EXPECT_EQ(inputDesc["name"], "inputNameList3");
    }
    index++;
  }
}

TEST(TeFusionUTest, GetTbeOpInfo_001_ST) {
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");
  ge::OpDescPtr opDescPtr = std::make_shared<ge::OpDesc>("matmul", "Matmul");
  ge::NodePtr nodeMatmul = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  TbeOpInfoCache::Instance().tbeOpInfoMap_.clear();
  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  bool res = te::fusion::TeFusionManager::GetInstance()->SetOpParamsL1Info(nodeMatmul.get());
  EXPECT_EQ(res, false);
}

TEST(TeFusionUTest, IsFileUsed_ST) {
  std::string fileName = "dummy.txt";
  bool res = TeFileUtils::IsFileUsed(fileName);
  EXPECT_EQ(res, true);
}

TEST(TeFusionUTest, Check_prebuilt_options_in_json_ST) {
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");
  ge::OpDescPtr opDescPtr = std::make_shared<ge::OpDesc>("matmul", "Matmul");
  ge::AttrUtils::SetBool(opDescPtr, "_is_custom_op", false);
  ge::NodePtr nodeMatmul = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  std::vector<ge::Node *> teGraphNode;
  teGraphNode.push_back(nodeMatmul.get());
  auto task = std::make_shared<te::fusion::OpBuildTask>(
      te::fusion::OpBuildTask{0, 0, 0, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_SUCC});
  TbeOpInfo opinfo("matmul", "mul%", "Mul", "AICore");
  opinfo.SetRealName("matmul");
  task->pPrebuildOp = &opinfo;
  TbeOpInfoPtr pTbeOp = std::make_shared<TbeOpInfo>(opinfo);
  task->pTbeOpInfo = pTbeOp;
  task->buildType = te::ACCURATELY_BUILD;
  task->kernel = "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd666_pre";

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;

  OpBuildTaskResultPtr opResPtr = std::make_shared<OpBuildTaskResult>();
  opResPtr->preCompileRetPtr = std::make_shared<PreCompileResult>("");
  opResPtr->preCompileRetPtr->prebuiltOptions = "json_str";
  opResPtr->preCompileRetPtr->opPattern = "Opaque";
  opResPtr->preCompileRetPtr->coreType = "AiCore";

  bool res = te::fusion::TeFusionManager::GetInstance()->SetPreBuildResult(task, opResPtr);
  EXPECT_EQ(res, true);

  std::string cacheFile = TeCacheManager::Instance().cache_dir_path_ +
                          "/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd666_pre.json";
  std::string cacheFilePath = te::fusion::RealPath(cacheFile);
  EXPECT_EQ(cacheFilePath.empty(), false);

  nlohmann::json jsonValue;
  res = te::fusion::TeFileUtils::GetJsonValueFromJsonFile(cacheFilePath, jsonValue);
  EXPECT_EQ(jsonValue.at("pattern").get<std::string>(), "Opaque");
  EXPECT_EQ(jsonValue.at("coreType").get<std::string>(), "AiCore");
  EXPECT_EQ(jsonValue.at("prebuilt_options").get<std::string>(), "json_str");
  te::fusion::TeFileUtils::DeleteFile(cacheFile);
}

TEST(TeFusionUtil, FilterJsonValueFromJsonListByKey_will_filter_ST) {
  json testJson = {{{"key", "1"}, {"name", "a"}},
                   {{"key", "2"}, {"name", "b"}},
                   {{"key", "3"}, {"name", "c"}},
                   {{"key", "1"}, {"name", "d"}}};

  auto ret = TeJsonUtils::FilterJsonValueFromJsonListByKey(string("key"), string("1"), testJson);
  EXPECT_TRUE(ret);
  for (auto n : testJson) {
    EXPECT_EQ(n["key"], string("1")) << "Json node(" << n.dump() << ") not match key.";
  }
}

TEST(TeFusionUTest, Test_SetNodeCompileInfoAttr_ST) {
  MOCKER(AttrUtils::SetStr)
      .expects(exactly(3))
      .will(returnValue(false))
      .then(returnValue(true))
      .then(returnValue(false));

  OpDescPtr newOpDesc = std::make_shared<OpDesc>();
  newOpDesc->SetName("relu");

  OpBuildTaskResultPtr opRes = std::make_shared<OpBuildTaskResult>();

  opRes->compile_info_key = "compile_info_key";
  opRes->compile_info_str = "compile_info_str";

  // test for saving compile_info_json error
  SetNodeCompileInfoAttr(newOpDesc, opRes);

  // test for saving compile_info_key error
  SetNodeCompileInfoAttr(newOpDesc, opRes);

  GlobalMockObject::verify();
}

TEST(TeFusionUTest, SetMaxOpCahceSize_001_ST) {
  TeCacheSpaceManager fusion_serial = TeCacheSpaceManager::Instance();
  fusion_serial.maxOpCacheSize_ = 4;
  int64_t maxOpCacheSize = fusion_serial.GetMaxOpCacheSize();
  EXPECT_EQ(maxOpCacheSize, 4);
}

TEST(TeFusionUTest, SetMaxOpCahceSize_00_ST) {
  TeCacheSpaceManager fusion_serial = TeCacheSpaceManager::Instance();
  string str1 = "";
  string str2 = "";
  fusion_serial.UpdateOpCacheSizeCfg(str1, str2);
}

TEST(TeFusionUTest, Test_bin_version_match_ST) {
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te_hgl");
  ge::OpDescPtr opDescPtr = std::make_shared<ge::OpDesc>("conv2d_backprop_input", "Conv2d_backprop_input");
  ge::NodePtr nodeConv2d = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  std::vector<ge::Node *> teGraphNode;
  teGraphNode.push_back(nodeConv2d.get());
  auto opTask = std::make_shared<te::fusion::OpBuildTask>(
      te::fusion::OpBuildTask{0, 0, 0, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_SUCC});
  bool bres = te::fusion::BinaryManager::Instance().CheckReuseBinaryCondition(opTask);
  EXPECT_EQ(true, bres);
}

TEST(TeFusionUTest, Test_Rm_KernelTempDir_ST) {
  SignalManager::Instance().kernelTempDirSet_.clear();
  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  const std::string kernelMetaTmepPath = currentFilePath + "/kernel_meta/kernel_meta_temp_123456777777";
  CreateDir(kernelMetaTmepPath);
  SignalManager::Instance().SaveKernelTempDir(kernelMetaTmepPath);
  SignalManager::Instance().RmKernelTempDir(kernelMetaTmepPath.data());
}
