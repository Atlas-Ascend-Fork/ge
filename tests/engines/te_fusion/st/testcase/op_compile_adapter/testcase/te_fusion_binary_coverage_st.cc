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
#include <stdio.h>
#include <stdlib.h>
#include <tuple>
#include <iostream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <mockcpp/mockcpp.hpp>
#include <mockcpp/ChainingMockHelper.h>
#include <gtest/gtest_pred_impl.h>
#include "../stub/Python_stub.h"
#include "common_stub.h"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>

#define private public
#define protected public
#include "graph/node.h"
#include "graph/op_desc.h"
#include "tensor_engine/fusion_api.h"
#include "compile/opcompiler_fusion_manager.h"
#include "register/op_check.h"
#include "common/common_utils.h"
#include "common/fusion_common.h"
#include "common/tbe_op_info_cache.h"
#include "common/te_config_info.h"
#include "common/te_file_utils.h"
#include "graph/ge_attr_value.h"
#include "graph/ge_tensor.h"
#include "graph/ascend_string.h"
#include "graph/utils/tensor_utils.h"
#include "graph/node.h"
#include "graph/operator.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "te_fusion_base.h"
#include "binary/generate_simple_key.h"
#include "binary/fusion_binary_info.h"
#include "binary/binary_manager.h"
#include "cache/te_cache_space_manager.h"
#include "cache/te_cache_manager.h"
#include "base/registry/op_impl_space_registry_v2.h"
#include "exe_graph/lowering/kernel_run_context_builder.h"
#include "graph/ge_local_context.h"
#include "binary/shape_generalization.h"

namespace {  // 内部链接，避免与原 ST 文件的 helper 重复定义

using namespace std;
using namespace testing;
using namespace ge;
using namespace te;
using namespace te::fusion;
using TbeOpInfoPtr = std::shared_ptr<te::TbeOpInfo>;

class TeFusionBinarySTest : public testing::Test {
 public:
  TeFusionBinarySTest() {}

 protected:
  virtual void SetUp() {}
  virtual void TearDown() {
    GlobalMockObject::verify();
    GlobalMockObject::reset();
  }

 protected:
};

void CreateOfile(std::string &fileName) {
  std::string currentFilePath =
      GetCodeDir() + "/tests/engines/nn_engine/st/testcase/op_compile_adapter/stub/binary_stub";
  if (te::fusion::RealPath(currentFilePath).empty()) {
    currentFilePath = "../../../../../../../../../llt/atc/opcompiler/te_fusion/st/stub/binary_stub";
  }
  std::string filePath = te::fusion::RealPath(currentFilePath) + fileName;
  FILE *fp = fopen(filePath.c_str(), "w+");
  if (fp == nullptr) {
    printf("Open file[%s] failed. \r\n", filePath.c_str());
    return;
  }
  int res = chmod(filePath.c_str(), 0640);
  if (res == -1) {
    printf("Update file[%s] authority failed. \r\n", filePath.c_str());
    fclose(fp);
    return;
  }
  fclose(fp);
}

bool testFunc(const ge::Operator &op, ge::AscendString &result) {
  return true;
}

UINT32 GenSimplifiedKeyKernelFuncStub(gert::TilingContext *tiling_context, ge::char_t *res) {
  strcat_s(res, 255, "p=[null,null]/float");
  return 0;
}

}  // namespace

TEST(TeFusionBinaryUTest, test_GetBinaryInfoConfigPath_ST) {
  string binaryPath = "./llt/atc/opcompiler/te_fusion/ut/stub/binary_stub/ai_core/tbe/config/";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::ShortSocVersion)] =
      "ascend910b";
  string configRealPath = "";
  BinaryInfoBasePtr binaryInfoPtr = std::make_shared<BinaryInfoBase>();
  binaryInfoPtr->GetBinaryInfoConfigPath(binaryPath, configRealPath, false, "");
}

TEST(TeFusionBinaryUTest, test_SetBinaryConfigPaths_ST) {
  uint64_t implyType = 6;
  string path = "./llt/atc/opcompiler/te_fusion/ut/stub/binary_stub/ai_core/tbe/kernel/";
  BinaryManager::Instance().SetBinaryConfigPaths(implyType, path);
  BinaryManager::Instance().binaryConfigPathMap_ = {{1, ""}};
  BinaryManager::Instance().ParseAllBinaryInfoConfigPath();
}

TEST(TeFusionBinaryUTest, deterministicReuse_WhenCacheIgnore_OptionTrue_WillReuse_ST) {
  DoTestDeterministicReuse("ignore", "true", true);
}

TEST(TeFusionBinaryUTest, deterministicReuse_WhenCacheFalse_OptionTrue_WillNotReuse_ST) {
  DoTestDeterministicReuse("false", "true", false);
}

TEST(TeFusionBinaryUTest, deterministicReuse_WhenCacheTrue_OptionFalse_WillNotReuse_ST) {
  DoTestDeterministicReuse("true", "false", false);
}

TEST(TeFusionBinaryUTest, deterministicReuse_WhenCacheFalse_OptionFalse_WillReuse_ST) {
  DoTestDeterministicReuse("false", "false", true);
}

TEST(TeFusionBinaryUTest, test_check_spec_shape_reuse_success_ST) {
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  BinaryTeFusionCreateSingleNodeGraphV2(owner_graph, teGraphNode, false, 0);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = ACCURATELY_BUILD;

  std::string currentFilePath =
      GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter/stub/binary_stub";
  BinaryManager::Instance().binaryOppPath_.clear();
  BinaryManager::Instance().binaryOppPath_.emplace(6, te::fusion::RealPath(currentFilePath) + "/");
  BinaryManager::Instance().binaryOppKernelPath_.clear();
  BinaryManager::Instance().binaryOppKernelPath_.emplace(6, te::fusion::RealPath(currentFilePath) + "/");
  BinaryManager::Instance().binAdkVersionMap_.clear();
  BinaryManager::Instance().binAdkVersionMap_.emplace(6, "1.73.t1.0.b010");
  BinaryManager::Instance().binOppVersionMap_.clear();
  BinaryManager::Instance().binOppVersionMap_.emplace(6, "1.73.t1.0.b010");

  TeConfigInfo::Instance().adkVersion_ = "1.73.t1.0.b010";
  TeConfigInfo::Instance().oppVersion_ = "1.73.t1.0.b010";
  ge::GetThreadLocalContext().global_options_[ge::BUILD_INNER_MODEL] = "true";

  TbeOpInfo opInfo("fill", "", "Fill", "AIcoreEngine");  // name as \stub\binary_stub\json file name
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  BinaryAddOpParamToTbeOpInfo({1, 2}, "float16", opName, "input0", range, true, opInfo);
  BinaryAddOpParamToTbeOpInfo({1, 2}, "int64", opName, "output0", range, false, opInfo);
  opInfo.SetBuildType(ACCURATELY_BUILD);
  BinaryAddAttrToTbeOpInfo(opInfo);
  TbeAttrValue attr_var("_dst_type", (int8_t)1);
  attr_var.SetIsDefaultValue(true);
  opInfo.AddAttrValue(attr_var);

  OpDescPtr opdesc1;
  std::string opType = "Fill";
  vector<string> inputnameList;
  inputnameList.push_back("data_0");
  inputnameList.push_back("data_0:1");

  vector<GeTensorDesc> inputdescList;
  vector<GeTensorDesc> outputdescList;
  GeTensorDesc input_desc1;
  GeTensorDesc input_desc2;
  GeTensorDesc output_desc1;
  GeTensorDesc output_desc2;
  FillTensorDesc(input_desc1, {-1, -1}, DT_FLOAT16);
  FillTensorDesc(input_desc2, {-1, -1}, DT_FLOAT16);
  inputdescList.push_back(input_desc1);
  inputdescList.push_back(input_desc2);

  FillTensorDesc(output_desc1, {-1, -1}, DT_FLOAT16);
  FillTensorDesc(output_desc2, {-1, -1}, DT_FLOAT16);
  outputdescList.push_back(output_desc1);
  outputdescList.push_back(output_desc2);

  opdesc1 =
      CreateOpDesc(opName, opType, 0, "RT_DEV_BINARY_MAGIC_ELF", 1, inputnameList, 2, inputdescList, outputdescList);

  vector<string> variableValue;
  variableValue.push_back("_input_name_key");
  variableValue.push_back("_output_name_key");
  ge::AttrUtils::SetListStr(opdesc1, "variable_attr", variableValue);

  NodePtr nodePoint1 = owner_graph->AddNode(opdesc1);
  opInfo.SetNode(nodePoint1);

  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opdesc1, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);
  pTbeOp->SetBuildType(ACCURATELY_BUILD);
  task->pTbeOpInfo = pTbeOp;

  std::string strategy;
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  printf("res is %d.", res);
  EXPECT_EQ(res, OP_BUILD_SUCC);
  auto geGraphOptions = ge::GetThreadLocalContext().GetAllGraphOptions();
  geGraphOptions.emplace(ge::OP_DEBUG_OPTION, "oom");
  ge::GetThreadLocalContext().SetGraphOption(geGraphOptions);
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
}

TEST(TeFusionBinaryUTest, test_CustomMode_ST) {
  TeCacheSpaceManager &fusion_serial = TeCacheSpaceManager::Instance();

  MOCKER_CPP(&te::fusion::BinaryInfoBase::GetBinaryInfoConfigPath,
             bool (te::fusion::BinaryInfoBase::*)(const string &, std::string &, const bool &, const std::string &)
                 const)
      .stubs()
      .will(invoke(GetBinaryInfoConfigPath_Stub));

  MOCKER(optiling::OpCheckFuncRegistry::GetGenSimplifiedKeyFun)
      .stubs()
      .will(returnValue(optiling::GEN_SIMPLIFIEDKEY_FUNC(&GenSimplifiedkeyStub)));

  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::ShortSocVersion)] =
      "910B";
  TeFusionManager *pInstance = te::fusion::TeFusionManager::GetInstance();
  MOCKER_CPP(&te::fusion::BinaryInfoBase::GetBinaryInfoConfigPath,
             bool (te::fusion::BinaryInfoBase::*)(const string &, std::string &, const bool &, const std::string &)
                 const)
      .stubs()
      .will(invoke(GetBinaryInfoConfigPath_Stub));
  BinaryManager::Instance().binaryConfigPathMap_ = {{6, ""}};
  BinaryManager::Instance().ParseAllBinaryInfoConfigPath();
  BinaryInfoBasePtr binaryInfoPtr = BinaryManager::Instance().binaryInfoPtrMap_[6];
  std::string configJsonPath = "";
  bool res = binaryInfoPtr->ParseBinaryInfoFile(configJsonPath, false);
  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  TbeOpInfo opInfo("padV2", "", "PadV2", "AIcoreEngine");
  TbeOpInfoPtr pTbeOp = std::make_shared<TbeOpInfo>(opInfo);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int64", "ND", "input0", range, true, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int32", "ND", "input1", range, true, pTbeOp, TT_DYN);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int16", "ND", "input2", range, true, pTbeOp, TT_OPT);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int8", "ND", "output", range, false, pTbeOp, TT_OPT);
  TbeOpInfoCache::Instance().tbeOpInfoMap_.clear();
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("padV2", pTbeOp);
  std::string strVal = "reflect";
  TbeAttrValue attr_var("mode", strVal);
  pTbeOp->AddAttrValue(attr_var);
  std::vector<TbeOpParam> inputs;
  std::vector<TbeOpParam> outputs;
  std::vector<TbeAttrValue> attrValues;
  pTbeOp->GetInputs(inputs);
  pTbeOp->GetOutputs(outputs);
  pTbeOp->GetAttrValues(attrValues);
  GenerateSimpleKey generateKeyTest1 = {"PadV2", SimpleKeyModeType::SIMPLE_MODE, "test", "false", true};
  res = generateKeyTest1.CheckParamSetDefaultVal();
  EXPECT_EQ(res, false);
  GenerateSimpleKey generateKeyTest2 = {"PadV2", SimpleKeyModeType::SIMPLE_MODE, "high_performance", "test", true};
  res = generateKeyTest2.CheckParamSetDefaultVal();
  EXPECT_EQ(res, false);
  GenerateSimpleKey generateKeyTest3 = {"", SimpleKeyModeType::SIMPLE_MODE, "high_performance", "test", true};
  res = generateKeyTest2.CheckParamSetDefaultVal();
  EXPECT_EQ(res, false);
  GenerateSimpleKey generateKey = {"PadV2", SimpleKeyModeType::CUSTOM_MODE, "high_performance", "false", true};
  generateKey.SetInputs(inputs);
  generateKey.SetOutputs(outputs);
  generateKey.SetAttrs(attrValues);
  generateKey.SetBinaryInfoPtr(binaryInfoPtr);
  generateKey.SetOpInfoPtr(pTbeOp);

  std::string simpleKeystr;
  res = generateKey.GenerateSimpleKeyStr(simpleKeystr);
  EXPECT_EQ(res, false);

  ge::OpDescPtr opDescPtr = std::make_shared<ge::OpDesc>("pad", "PadV2");
  AddTensorToOpDesc(true, "input0", {-1, -1}, ge::Format::FORMAT_ND, DT_INT64, range, opDescPtr);
  AddTensorToOpDesc(true, "input1", {-1, -1}, ge::Format::FORMAT_ND, DT_INT32, range, opDescPtr);
  AddTensorToOpDesc(true, "input2", {-1, -1}, ge::Format::FORMAT_ND, DT_INT16, range, opDescPtr);
  AddTensorToOpDesc(false, "output", {-1, -1}, ge::Format::FORMAT_ND, DT_INT64, range, opDescPtr);
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, nullptr);
  pTbeOp->SetNode(nodePtr);
}

TEST(TeFusionBinaryUTest, test_SetBinaryConstValue_ST) {
  TeFusionManager *pInstance = te::fusion::TeFusionManager::GetInstance();

  TbeOpTensor tensor("x", {3}, "float32", "ND");

  // const value isn't null
  std::vector<float> const_value1;
  const_value1.push_back(1.0);
  const_value1.push_back(std::numeric_limits<float>::quiet_NaN());
  const_value1.push_back(std::numeric_limits<float>::infinity());
  const_value1.push_back(-std::numeric_limits<float>::infinity());

  TbeAttrValue attrValue1("x", const_value1);
  tensor.SetConstValue(attrValue1);

  nlohmann::json curDynamicInfo;
  te::fusion::ShapeGeneralization::SetBinaryConstValue(tensor, curDynamicInfo);
  printf("jsonRes is %s\n", curDynamicInfo.dump().c_str());
  EXPECT_EQ(curDynamicInfo.contains("const_value_null_desc"), true);
  EXPECT_EQ(curDynamicInfo["const_value_null_desc"][1], "nan");
  EXPECT_EQ(curDynamicInfo["const_value_null_desc"][2], "inf");
  EXPECT_EQ(curDynamicInfo["const_value_null_desc"][3], "-inf");

  // const value is list null
  std::vector<float> const_value2;
  const_value2.push_back(1.0);
  TbeAttrValue attrValue2("x", const_value2);
  tensor.SetConstValue(attrValue2);
  nlohmann::json curDynamicInfo2;
  te::fusion::ShapeGeneralization::SetBinaryConstValue(tensor, curDynamicInfo2);
  printf("jsonRes is %s\n", curDynamicInfo2.dump().c_str());
  EXPECT_EQ(curDynamicInfo2.contains("const_value_null_desc"), false);

  // const value is list null
  TbeAttrValue attrValue3("x", 2.0);
  tensor.SetConstValue(attrValue3);
  nlohmann::json curDynamicInfo3;
  te::fusion::ShapeGeneralization::SetBinaryConstValue(tensor, curDynamicInfo3);
  printf("jsonRes is %s\n", curDynamicInfo3.dump().c_str());
  EXPECT_EQ(curDynamicInfo3.contains("const_value_null_desc"), false);
}

TEST(TeFusionBinaryUTest, test_GenerateNormalizeFusionAttrTmpJson_ST) {
  TeFusionManager *pInstance = te::fusion::TeFusionManager::GetInstance();

  TbeOpInfo op_info1("Range", "", "Range", "AIcoreEngine");
  TbeOpInfoPtr op_info1_ptr = std::make_shared<TbeOpInfo>(op_info1);
  std::vector<float> const_value1;
  const_value1.push_back(std::numeric_limits<float>::quiet_NaN());
  const_value1.push_back(std::numeric_limits<float>::infinity());
  const_value1.push_back(-std::numeric_limits<float>::infinity());
  std::vector<float> const_value2;
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "start", const_value1, true, op_info1);
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "limit", const_value1, true, op_info1);
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "delta", const_value1, true, op_info1);
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "delta", const_value2, false, op_info1);

  // const value is null
  TbeOpInfo op_info2("Range", "", "Range", "AIcoreEngine");
  TbeOpInfoPtr op_info2_ptr = std::make_shared<TbeOpInfo>(op_info2);
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "start", const_value2, true, op_info2);
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "limit", const_value2, true, op_info2);
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "delta", const_value2, true, op_info2);
  AddOpParamToTbeOpInfoV3({3}, "float", "ND", "delta", const_value2, false, op_info2);
}

TEST(TeFusionBinaryUTest, test_MatchSimpleKey5_ST) {
  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  ge::OpDescPtr opDescPtr = std::make_shared<ge::OpDesc>("mul", "Mul");
  std::vector<std::pair<int64_t, int64_t>> range;
  std::vector<std::pair<int64_t, int64_t>> range1 = {{1, 10}, {1, 10}};
  AddTensorToOpDesc(true, "input0", {-1, -1}, FORMAT_NCHW, DT_INT64, range1, opDescPtr);
  AddTensorToOpDesc(true, "input1", {-1, -1}, FORMAT_NCHW, DT_INT64, range1, opDescPtr);
  AddTensorToOpDesc(false, "output", {9, 2, 3, 4}, FORMAT_NHWC, DT_INT64, range, opDescPtr);

  vector<string> variableValue;
  variableValue.push_back("_input_name_key");
  variableValue.push_back("_output_name_key");
  ge::AttrUtils::SetListStr(opDescPtr, "variable_attr", variableValue);
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  teGraphNode.push_back(nodePtr.get());
  std::string opName = teGraphNode[0]->GetName();

  auto opTask = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  opTask->kernel = "te_mul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd763";

  opTask->buildType = FUZZILY_BUILD;
  opTask->newCompile = true;
  opTask->kernel = "te_mul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd763";

  TbeOpInfo opInfo("mul", "", "Mul", "AIcoreEngine");
  TbeOpInfoPtr pTbeOp = std::make_shared<TbeOpInfo>(opInfo);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int64", "NCHW", "input0", range1, true, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int64", "NCHW", "input1", range1, true, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({9, 2, 3, 4}, "int64", "NHWC", "output", range, false, pTbeOp, TT_REQ);

  TbeOpInfoCache::Instance().tbeOpInfoMap_.clear();
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  TbeAttrValue attr_var("_input_name_key", (int8_t)1);
  attr_var.SetIsDefaultValue(true);
  pTbeOp->AddAttrValue(attr_var);
  TbeAttrValue attr_var_1("_dst_type", (int8_t)1);
  attr_var.SetIsDefaultValue(true);
  pTbeOp->AddAttrValue(attr_var_1);
  pTbeOp->SetNode(nodePtr);

  std::map<std::string, std::string> options;
  options["deterministic"] = "true";
  options["ge.opDebugLevel"] = "1";
  (void)pTbeOp->SetOptions(options);
  pTbeOp->SetOpImplMode("default");

  TeFusionManager *pInstance = te::fusion::TeFusionManager::GetInstance();
  std::string currentFilePath =
      GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter/stub/binary_stub";
  std::string jsonFilePath = te::fusion::RealPath(currentFilePath) + "/" +
                             "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  res = BinaryManager::Instance().SetBinaryReuseResult(opTask, jsonFilePath);

  jsonFilePath = "testfile";
  res = BinaryManager::Instance().SetOmBinaryReuseResult(opTask, jsonFilePath);
  EXPECT_EQ(res, false);

  nlohmann::json binaryListJson;
  res = BinaryManager::Instance().GetJsonValueByJsonFilePath(jsonFilePath, binaryListJson);
  EXPECT_EQ(res, false);
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyWithDeterministicLevel_ST) {
  BinaryInfoBasePtr binaryInfoPtr = CreateBinaryInfoPtrForSimpleKeyTest();
  ASSERT_NE(binaryInfoPtr, nullptr);

  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  TbeOpInfo opInfo("padV2", "", "PadV2", "AIcoreEngine");
  TbeOpInfoPtr pTbeOp = std::make_shared<TbeOpInfo>(opInfo);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int64", "ND", "input0", range, true, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int32", "ND", "input1", range, true, pTbeOp, TT_DYN);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int16", "ND", "input2", range, true, pTbeOp, TT_OPT);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "int8", "ND", "output", range, false, pTbeOp, TT_OPT);
  TbeOpInfoCache::Instance().tbeOpInfoMap_.clear();
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("padV2", pTbeOp);
  std::string strVal = "reflect";
  TbeAttrValue attr_var("mode", strVal);
  pTbeOp->AddAttrValue(attr_var);
  std::vector<TbeOpParam> inputs;
  std::vector<TbeOpParam> outputs;
  std::vector<TbeAttrValue> attrValues;
  pTbeOp->GetInputs(inputs);
  pTbeOp->GetOutputs(outputs);
  pTbeOp->GetAttrValues(attrValues);

  // 确定性等级为 2 时，等级以 dt=2 的形式追加在 impl mode 之后
  GenerateSimpleKey generateKey = {"PadV2", SimpleKeyModeType::COMPATIBLE_MODE, "high_performance", "false", true, "2"};
  generateKey.SetInputs(inputs);
  generateKey.SetOutputs(outputs);
  generateKey.SetAttrs(attrValues);
  generateKey.SetBinaryInfoPtr(binaryInfoPtr);
  std::string simpleKeystr;
  EXPECT_EQ(generateKey.GenerateSimpleKeyStr(simpleKeystr), true);
  EXPECT_EQ(simpleKeystr, "PadV2/d=0,p=1,dt=2/9,2/3,2/6,2/2,2/reflect");

  // 确定性等级为 0 时同样生成 dt=0
  GenerateSimpleKey generateKeyWithoutLevel = {
      "PadV2", SimpleKeyModeType::COMPATIBLE_MODE, "high_performance", "false", true, "0"};
  generateKeyWithoutLevel.SetInputs(inputs);
  generateKeyWithoutLevel.SetOutputs(outputs);
  generateKeyWithoutLevel.SetAttrs(attrValues);
  generateKeyWithoutLevel.SetBinaryInfoPtr(binaryInfoPtr);
  std::string simpleKeystrWithoutLevel;
  EXPECT_EQ(generateKeyWithoutLevel.GenerateSimpleKeyStr(simpleKeystrWithoutLevel), true);
  EXPECT_EQ(simpleKeystrWithoutLevel, "PadV2/d=0,p=1,dt=0/9,2/3,2/6,2/2,2/reflect");

  // 关闭确定性等级后生成历史格式的 key，用于匹配未携带 dt 的旧二进制
  std::string simpleKeystrNoLevel;
  EXPECT_EQ(generateKeyWithoutLevel.GenerateSimpleKeyStr(simpleKeystrNoLevel, false), true);
  EXPECT_EQ(simpleKeystrNoLevel, "PadV2/d=0,p=1/9,2/3,2/6,2/2,2/reflect");
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyWithFormatAgnostic_ST) {
  BinaryInfoBasePtr binaryInfoPtr = CreateBinaryInfoPtrForSimpleKeyTest();
  ASSERT_NE(binaryInfoPtr, nullptr);

  TbeOpInfoPtr pTbeOp = nullptr;
  CreateAbsOpInfoForSimpleKeyTest("NCHW", pTbeOp);
  ASSERT_NE(pTbeOp, nullptr);
  std::vector<TbeOpParam> inputs;
  std::vector<TbeOpParam> outputs;
  pTbeOp->GetInputs(inputs);
  pTbeOp->GetOutputs(outputs);

  GenerateSimpleKey generateKey = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true};
  generateKey.SetInputs(inputs);
  generateKey.SetOutputs(outputs);
  generateKey.SetBinaryInfoPtr(binaryInfoPtr);

  // formatMode 为 static_nd_agnostic，动态 shape 场景下 NCHW 被泛化为 ND
  std::string agnosticKey;
  EXPECT_EQ(generateKey.GenerateSimpleKeyStr(agnosticKey), true);
  EXPECT_EQ(agnosticKey, "Abs/d=0,p=0,dt=0/0,2/0,2");

  // 关闭 format 泛化后，使用节点原始 format 生成 simplified key
  std::string originFormatKey;
  EXPECT_EQ(generateKey.GenerateSimpleKeyStr(originFormatKey, true, false), true);
  EXPECT_EQ(originFormatKey, "Abs/d=0,p=0,dt=0/0,0/0,0");
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyCandidatesWithFallback_ST) {
  BinaryInfoBasePtr binaryInfoPtr = CreateBinaryInfoPtrForSimpleKeyTest();
  ASSERT_NE(binaryInfoPtr, nullptr);

  TbeOpInfoPtr pTbeOp = nullptr;
  CreateAbsOpInfoForSimpleKeyTest("NCHW", pTbeOp);
  ASSERT_NE(pTbeOp, nullptr);
  std::vector<TbeOpParam> inputs;
  std::vector<TbeOpParam> outputs;
  pTbeOp->GetInputs(inputs);
  pTbeOp->GetOutputs(outputs);

  GenerateSimpleKey generateKey = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true, "2"};
  generateKey.SetInputs(inputs);
  generateKey.SetOutputs(outputs);
  generateKey.SetBinaryInfoPtr(binaryInfoPtr);

  std::vector<std::string> simpleKeys;
  EXPECT_EQ(generateKey.GenerateSimpleKeyCandidates(simpleKeys), true);
  ASSERT_EQ(simpleKeys.size(), 4);
  EXPECT_EQ(simpleKeys[0], "Abs/d=0,p=0,dt=2/0,2/0,2");
  EXPECT_EQ(simpleKeys[1], "Abs/d=0,p=0/0,2/0,2");
  EXPECT_EQ(simpleKeys[2], "Abs/d=0,p=0,dt=2/0,0/0,0");
  EXPECT_EQ(simpleKeys[3], "Abs/d=0,p=0/0,0/0,0");

  // 带确定性等级的 key 在历史二进制中不存在，回退到不带等级的 key 匹配成功
  std::string jsonFilePath;
  EXPECT_EQ(binaryInfoPtr->MatchSimpleKey("Abs", simpleKeys[0], jsonFilePath), false);
  EXPECT_EQ(binaryInfoPtr->MatchSimpleKey("Abs", simpleKeys[1], jsonFilePath), true);
  EXPECT_EQ(jsonFilePath, "ascend910/abs/Abs_5c5e58e043224cccf51a06108010ae13_high_performance.json");
  // 历史二进制中没有原始 format 的 key，原始 format 的候选匹配失败
  EXPECT_EQ(binaryInfoPtr->MatchSimpleKey("Abs", simpleKeys[3], jsonFilePath), false);
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyCandidatesWithoutFallback_ST) {
  BinaryInfoBasePtr binaryInfoPtr = CreateBinaryInfoPtrForSimpleKeyTest();
  ASSERT_NE(binaryInfoPtr, nullptr);

  // 原始 format 即为 ND，format 泛化不产生新的候选，仅保留不带 dt 的历史格式回退 key
  TbeOpInfoPtr pTbeOp = nullptr;
  CreateAbsOpInfoForSimpleKeyTest("ND", pTbeOp);
  ASSERT_NE(pTbeOp, nullptr);
  std::vector<TbeOpParam> inputs;
  std::vector<TbeOpParam> outputs;
  pTbeOp->GetInputs(inputs);
  pTbeOp->GetOutputs(outputs);

  GenerateSimpleKey generateKey = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true, "0"};
  generateKey.SetInputs(inputs);
  generateKey.SetOutputs(outputs);
  generateKey.SetBinaryInfoPtr(binaryInfoPtr);

  std::vector<std::string> simpleKeys;
  EXPECT_EQ(generateKey.GenerateSimpleKeyCandidates(simpleKeys), true);
  ASSERT_EQ(simpleKeys.size(), 2);
  EXPECT_EQ(simpleKeys[0], "Abs/d=0,p=0,dt=0/0,2/0,2");
  EXPECT_EQ(simpleKeys[1], "Abs/d=0,p=0/0,2/0,2");
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyImplModeUnknown_ST) {
  GenerateSimpleKey key = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true};
  EXPECT_EQ(key.GenerateImplMode("unknown_mode"), "");
  EXPECT_EQ(key.GenerateImplMode("default"), "p=0");
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyDeterminAndLevel_ST) {
  GenerateSimpleKey key = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true, "3"};
  EXPECT_EQ(key.GenerateDetermin("true"), "d=1");
  EXPECT_EQ(key.GenerateDetermin("false"), "d=0");
  EXPECT_EQ(key.GenerateDeterminLevel(), ",dt=3");
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyFormatNormalize_ST) {
  GenerateSimpleKey key = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true};
  DtypeFormatMode ndAgnosticMode;
  ndAgnosticMode.formatMode.push_back(FORMAT_MODE_ND_AGNOSTIC);
  std::string ndFormat = "NCHW";
  EXPECT_TRUE(key.FormatNormalize(0, ndAgnosticMode, ndFormat));
  EXPECT_EQ(ndFormat, "ND");

  GenerateSimpleKey staticKey = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", false};
  DtypeFormatMode staticNdAgnosticMode;
  staticNdAgnosticMode.formatMode.push_back(FORMAT_STATIC_ND_AGNOSTIC);
  std::string staticFormat = "NCHW";
  EXPECT_TRUE(staticKey.FormatNormalize(0, staticNdAgnosticMode, staticFormat));
  EXPECT_EQ(staticFormat, "ND");

  DtypeFormatMode normalMode;
  normalMode.formatMode.push_back(FORMAT_MODE_NORMAL);
  std::string normalFormat = "NCHW";
  EXPECT_TRUE(key.FormatNormalize(0, normalMode, normalFormat));
  EXPECT_EQ(normalFormat, "NCHW");
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyDtypeNormalizeBool_ST) {
  GenerateSimpleKey key = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true};
  DtypeFormatMode boolMode;
  boolMode.dTypeMode.push_back(DTYPE_MODE_BOOL);
  std::string boolDtype = "bool";
  EXPECT_TRUE(key.DtypeNormalize(0, boolMode, boolDtype));
  EXPECT_EQ(boolDtype, "int8");
  std::string notBoolDtype = "int8";
  EXPECT_FALSE(key.DtypeNormalize(0, boolMode, notBoolDtype));

  DtypeFormatMode normalMode;
  normalMode.dTypeMode.push_back(DTYPE_MODE_NORMAL);
  std::string normalDtype = "float32";
  EXPECT_TRUE(key.DtypeNormalize(0, normalMode, normalDtype));
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyGenerateAttrsBool_ST) {
  GenerateSimpleKey key = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true};
  std::vector<TbeAttrValue> attrs;
  TbeAttrValue boolAttr("flag", true);
  std::string modeStr = "reflect";
  TbeAttrValue strAttr("mode", modeStr);
  attrs.push_back(boolAttr);
  attrs.push_back(strAttr);
  std::string attrsStr = key.GenerateAttrs(attrs);
  EXPECT_EQ(attrsStr, "/1,reflect");
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyCheckParamInvalid_ST) {
  GenerateSimpleKey invalidModeKey = {"Abs", static_cast<SimpleKeyModeType>(99), "default", "false", true};
  EXPECT_FALSE(invalidModeKey.CheckParamSetDefaultVal());

  GenerateSimpleKey invalidDetKey = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "bad_value", true};
  EXPECT_FALSE(invalidDetKey.CheckParamSetDefaultVal());

  GenerateSimpleKey emptyOpTypeKey = {"", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true};
  EXPECT_FALSE(emptyOpTypeKey.CheckParamSetDefaultVal());
}

TEST(TeFusionBinaryUTest, test_GenerateSimpleKeyMatchInOutPutCntMismatch_ST) {
  BinaryInfoBasePtr binaryInfoPtr = CreateBinaryInfoPtrForSimpleKeyTest();
  ASSERT_NE(binaryInfoPtr, nullptr);

  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  TbeOpInfo opInfo("abs_mismatch", "", "Abs", "AIcoreEngine");
  TbeOpInfoPtr pTbeOp = std::make_shared<TbeOpInfo>(opInfo);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "float32", "ND", "x", range, true, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "float32", "ND", "x2", range, true, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "float32", "ND", "y", range, false, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "float32", "ND", "y2", range, false, pTbeOp, TT_REQ);
  std::vector<TbeOpParam> inputs;
  std::vector<TbeOpParam> outputs;
  pTbeOp->GetInputs(inputs);
  pTbeOp->GetOutputs(outputs);

  GenerateSimpleKey key = {"Abs", SimpleKeyModeType::SIMPLE_MODE, "default", "false", true};
  key.SetBinaryInfoPtr(binaryInfoPtr);
  EXPECT_FALSE(key.MatchInOutPutCnt(inputs, "inputs"));
  EXPECT_FALSE(key.MatchInOutPutCnt(outputs, "outputs"));
}
