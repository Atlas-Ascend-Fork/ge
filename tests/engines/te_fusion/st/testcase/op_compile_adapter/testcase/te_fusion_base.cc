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
#define protected public

#include <gtest/gtest.h>
#include <mockcpp/mockcpp.hpp>
#include <mockcpp/ChainingMockHelper.h>

#include <dirent.h>
#include <algorithm>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <sys/file.h>
#include <vector>
#include <string>

#define private public

#include "graph/node.h"
#include "graph/op_desc.h"
#include "graph/debug/ge_attr_define.h"
#include "tensor_engine/fusion_api.h"
#include "compile/opcompiler_fusion_manager.h"
#include "python_adapter/python_api_call.h"
#include "common/common_utils.h"
#include "common/te_file_utils.h"
#include "common/tbe_op_info_cache.h"
#include "common/te_config_info.h"
#include "binary/binary_manager.h"

#include "graph/ge_attr_value.h"
#include "graph/ge_tensor.h"
#include "graph/utils/tensor_utils.h"
#include "graph/node.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/graph_utils.h"
#include "te_fusion_base.h"

using namespace std;
using namespace testing;
using namespace ge;
using namespace te;
using namespace te::fusion;

OpDescPtr CreateOpDesc(string name, string type, uint32_t id, string backend, uint32_t scopeId,
                       vector<string> &inputNameList, uint32_t DescListSize, vector<GeTensorDesc> &inputDescList,
                       vector<GeTensorDesc> &outputDescList) {
  OpDescPtr newOpDesc = std::make_shared<OpDesc>();

  newOpDesc->SetName(name);
  newOpDesc->SetType(type);
  newOpDesc->SetId(id);
  AttrUtils::SetStr(newOpDesc, ATTR_NAME_SESSION_GRAPH_ID, "session_id");
  AttrUtils::SetStr(newOpDesc, TVM_ATTR_NAME_MAGIC, backend);
  AttrUtils::SetInt(newOpDesc, ATTR_NAME_FUSION_SCOPE, scopeId);
  AttrUtils::SetStr(newOpDesc, "_pattern", "ElemWise");

  newOpDesc->SetInputName(inputNameList);

  for (uint32_t loop = 0; loop < inputDescList.size(); loop++) {
    newOpDesc->AddInputDesc(inputDescList[loop]);
  }

  for (uint32_t loop = 0; loop < outputDescList.size(); loop++) {
    newOpDesc->AddOutputDesc(outputDescList[loop]);
  }

  return newOpDesc;
}

void FillTensorDesc(GeTensorDesc &tensorDesc, vector<int64_t> shapeDims, DataType dataType) {
  GeShape newShape(shapeDims);
  tensorDesc.SetShape(newShape);
  tensorDesc.SetDataType(dataType);
}

void CreateFile(std::string &realPath) {
  FILE *fp = fopen(realPath.c_str(), "a+");  // create file first time
  if (fp == nullptr) {
    printf("Open file[%s] failed.", realPath.c_str());
    return;
  }
  fclose(fp);
}

void CreateDir(const std::string &kernelMetaTempDir) {
  std::string realPath = te::fusion::RealPath(kernelMetaTempDir);
  if (realPath.empty()) {
    int32_t ret = mkdir(const_cast<char *>(kernelMetaTempDir.c_str()), S_IRWXU | S_IRGRP | S_IXGRP);
    if (ret != 0) {
      printf("Creat dir[%s] failed, %s.", kernelMetaTempDir.c_str(), strerror(errno));
      return;
    }
  }
  return;
}

void ReplaceFileContent(std::string fileName, std::string oldStr, std::string newStr) {
  std::string line;
  std::vector<std::string> lines;
  std::ifstream infile(fileName);
  if (!infile.is_open()) {
    printf("file %s is not open", fileName.c_str());
  }
  std::string content((std::istreambuf_iterator<char>(infile)), std::istreambuf_iterator<char>());
  infile.close();

  std::ofstream outfile(fileName, std::ios::out);
  size_t pos = content.find(oldStr);
  if (pos != string::npos) {
    content.replace(pos, oldStr.length(), newStr);
  }
  outfile << content.c_str();
  outfile.close();
}

bool GetJsonFromJsonFile(const std::string &realPath, nlohmann::json &jsonInfo) {
  std::ifstream ifs(realPath);
  try {
    if (!ifs.is_open()) {
      printf("[GetJsonFromJsonFile] Open %s failed, file is already open.", realPath.c_str());
      return false;
    }
    ifs >> jsonInfo;
    ifs.close();
  } catch (const std::exception &e) {
    printf("Failed to convert file[%s] to Json. Error message is %s.", realPath.c_str(), e.what());
    ifs.close();
    return false;
  }
  return true;
}

bool WriteToJsonFile(const std::string &realPath, nlohmann::json &jsonInfo) {
  std::ofstream ofs(realPath);
  try {
    if (!ofs.is_open()) {
      printf("[WriteToJsonFile] Open %s failed, file is already open.", realPath.c_str());
      return false;
    }
    ofs << jsonInfo.dump(4);
    ofs.close();
  } catch (const std::exception &e) {
    printf("Failed to convert file[%s] to Json. Error message is %s.", realPath.c_str(), e.what());
    ofs.close();
    return false;
  }
  return true;
}

void AddTensorToOpDesc(bool isInput, std::string name, vector<int64_t> shape, Format format, DataType data_type,
                       std::vector<std::pair<int64_t, int64_t>> &range, OpDescPtr &opDescPtr) {
  ge::GeTensorDesc tensorDesc;
  tensorDesc.SetShape(ge::GeShape(shape));
  tensorDesc.SetOriginShape(ge::GeShape(shape));
  tensorDesc.SetShapeRange(range);
  tensorDesc.SetOriginShapeRange(range);
  tensorDesc.SetDataType(data_type);
  tensorDesc.SetOriginDataType(data_type);
  tensorDesc.SetFormat(format);
  tensorDesc.SetOriginFormat(format);
  if (isInput) {
    opDescPtr->AddInputDesc(name, tensorDesc);
  } else {
    opDescPtr->AddOutputDesc(name, tensorDesc);
  }
}

void AddOpParamToTbeOpInfo(std::vector<int64_t> shape, std::string dtype, std::string format, std::string name,
                           std::vector<std::pair<int64_t, int64_t>> &range, bool isInput, TbeOpInfo &op_info) {
  TbeOpParam opParam;
  std::vector<TbeOpTensor> tensors;
  TbeOpTensor tensor(name, shape, dtype, format);
  tensor.SetShapeRange(range);
  tensor.SetOriginShape(shape);
  tensor.SetOriginShapeRange(range);
  tensor.SetOriginFormat(format);

  if (name == "input12") {
    opParam.SetValueDepend(VALUE_DEPEND_OPTIONAL);
    TbeAttrValue attrValue("input12", (int32_t)1);
    tensor.SetConstValue(attrValue);
  }
  tensors.push_back(tensor);
  opParam.SetTensors(tensors);

  if (isInput) {
    op_info.AddInput(opParam);
  } else {
    op_info.AddOutput(opParam);
  }
}

void AddOpParamToTbeOpInfoPtr(std::vector<int64_t> shape, std::string dtype, std::string format, std::string name,
                              std::vector<std::pair<int64_t, int64_t>> &range, bool isInput, TbeOpInfoPtr op_info,
                              te::TensorType tType) {
  TbeOpParam opParam;
  std::vector<TbeOpTensor> tensors;
  TbeOpTensor tensor(name, shape, dtype, format);
  tensor.SetShapeRange(range);
  tensor.SetOriginShape(shape);
  tensor.SetOriginShapeRange(range);
  tensor.SetOriginFormat(format);
  tensors.push_back(tensor);
  opParam.SetTensors(tensors);
  opParam.SetType(tType);

  if (isInput) {
    op_info->AddInput(opParam);
  } else {
    op_info->AddOutput(opParam);
  }
}

std::string GetCodeDir() {
  static std::string gCachedCodeDir;
  if (gCachedCodeDir.empty()) {
    const char *code_path_ptr = std::getenv("AIR_CODE_DIR");
    if (code_path_ptr != nullptr) {
      gCachedCodeDir = string(code_path_ptr);
    }
  }
  return gCachedCodeDir;
}

void BinaryTeFusionCreateSingleNodeGraph(ComputeGraphPtr graph, std::vector<ge::Node *> &teGraphNode, bool isCustom) {
  OpDescPtr relu_op = std::make_shared<OpDesc>("matmul", "Activation");
  OpDescPtr data = std::make_shared<OpDesc>("DATA0", "Data");

  vector<int64_t> dims = {1, 2, 3, 4};
  GeShape shape(dims);

  GeTensorDesc in_desc1(shape);
  in_desc1.SetFormat(FORMAT_NCHW);
  in_desc1.SetDataType(DT_FLOAT16);
  relu_op->AddInputDesc("x", in_desc1);
  data->AddOutputDesc("x", in_desc1);

  GeTensorDesc out_desc1(shape);
  out_desc1.SetFormat(FORMAT_HWCN);
  out_desc1.SetDataType(DT_FLOAT16);
  relu_op->AddOutputDesc("y", out_desc1);

  vector<vector<int64_t>> sliceShapeAll;  // for SetSgtTensorSliceShape
  vector<int64_t> sliceShape = {1};
  sliceShapeAll.push_back(sliceShape);

  (void)ge::AttrUtils::SetListListInt(relu_op->MutableInputDesc(0), "_sgt_slice_shape", sliceShapeAll);
  (void)ge::AttrUtils::SetListListInt(relu_op->MutableInputDesc(0), "_sgt_ori_slice_shape", sliceShapeAll);

  GeTensorDesc in_desc3(shape);
  in_desc3.SetFormat(FORMAT_NCHW);
  in_desc3.SetDataType(DT_FLOAT16);
  data->AddInputDesc("z", in_desc3);

  NodePtr relu_node = graph->AddNode(relu_op);
  NodePtr data_node = graph->AddNode(data);
  GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), relu_node->GetInDataAnchor(0));
  ge::AttrUtils::SetInt(relu_node->GetOpDesc(), "_ascendc_sp_sub_id", 1);

  ge::AttrUtils::SetBool(relu_node->GetOpDesc(), "_is_custom_op", isCustom);
  if (isCustom) {
    ge::AttrUtils::SetInt(relu_node->GetOpDesc(), "_fe_imply_type", 2);
  } else {
    ge::AttrUtils::SetInt(relu_node->GetOpDesc(), "_fe_imply_type", 6);
  }
  teGraphNode.push_back(relu_node.get());
}

void BinaryTeFusionCreateSingleNodeGraphV2(ComputeGraphPtr graph, std::vector<ge::Node *> &teGraphNode, bool isCustom,
                                           int switchCase) {
  OpDescPtr relu_op = std::make_shared<OpDesc>("matmul", "Activation");
  OpDescPtr data = std::make_shared<OpDesc>("DATA0", "Data");

  vector<int64_t> dims;
  if (switchCase == 0) {
    dims = {-1, -1, -1, -1};
  } else if (switchCase == 1) {
    dims = {16, -1, 16, 16};
  }
  GeShape shape(dims);

  GeTensorDesc in_desc1(shape);
  in_desc1.SetFormat(FORMAT_NCHW);
  in_desc1.SetDataType(DT_FLOAT16);
  relu_op->AddInputDesc("x", in_desc1);
  data->AddOutputDesc("x", in_desc1);

  GeTensorDesc out_desc1(shape);
  out_desc1.SetFormat(FORMAT_HWCN);
  out_desc1.SetDataType(DT_FLOAT16);
  relu_op->AddOutputDesc("y", out_desc1);

  vector<vector<int64_t>> sliceShapeAll;  // for SetSgtTensorSliceShape
  vector<int64_t> sliceShape = {1};
  sliceShapeAll.push_back(sliceShape);

  (void)ge::AttrUtils::SetListListInt(relu_op->MutableInputDesc(0), "_sgt_slice_shape", sliceShapeAll);
  (void)ge::AttrUtils::SetListListInt(relu_op->MutableInputDesc(0), "_sgt_ori_slice_shape", sliceShapeAll);

  GeTensorDesc in_desc3(shape);
  in_desc3.SetFormat(FORMAT_NCHW);
  in_desc3.SetDataType(DT_FLOAT16);
  data->AddInputDesc("z", in_desc3);

  NodePtr relu_node = graph->AddNode(relu_op);
  NodePtr data_node = graph->AddNode(data);
  GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), relu_node->GetInDataAnchor(0));

  ge::AttrUtils::SetBool(relu_node->GetOpDesc(), "_is_custom_op", isCustom);
  if (isCustom) {
    ge::AttrUtils::SetInt(relu_node->GetOpDesc(), "_fe_imply_type", 2);
  } else {
    ge::AttrUtils::SetInt(relu_node->GetOpDesc(), "_fe_imply_type", 6);
  }
  ge::AttrUtils::SetBool(relu_node->GetOpDesc(), "op_jit_compile", false);
  teGraphNode.push_back(relu_node.get());
}

void BinaryAddOpParamToTbeOpInfo(std::vector<int64_t> shape, std::string dtype, std::string format, std::string name,
                                 std::vector<std::pair<int64_t, int64_t>> &range, bool isInput, TbeOpInfo &op_info) {
  TbeOpParam opParam;
  std::vector<TbeOpTensor> tensors;
  TbeOpTensor tensor(name, shape, dtype, format);
  tensor.SetShapeRange(range);
  tensor.SetOriginShape(shape);
  tensor.SetOriginShapeRange(range);
  tensor.SetOriginFormat(format);

  tensors.push_back(tensor);
  opParam.SetTensors(tensors);
  if (name == "input12") {
    opParam.SetValueDepend(VALUE_DEPEND_OPTIONAL);
  }

  if (isInput) {
    op_info.AddInput(opParam);
  } else {
    op_info.AddOutput(opParam);
  }
}

void BinaryAddAttrToTbeOpInfo(TbeOpInfo &opInfo) {
  TbeAttrValue attr_v_int8("axis", (int8_t)1);

  std::vector<int64_t> list_int64_v;
  list_int64_v.push_back(1);
  list_int64_v.push_back(2);
  TbeAttrValue attr_v_list_int64("axis1", list_int64_v);

  opInfo.AddAttrValue(attr_v_int8);
  opInfo.AddAttrValue(attr_v_list_int64);
}

bool GetBinaryInfoConfigPath_Stub(te::fusion::BinaryInfoBase *This, const std::string &configPath,
                                  std::string &configRealPath, bool isSuperKernel) {
  printf("GetBinaryInfoConfigPath_Stub \r\n");

  std::string currentFilePath =
      GetCodeDir() + "/tests/engines/nn_engine/st/testcase/op_compile_adapter/stub/binary_stub/binary_info_config.json";
  if (te::fusion::RealPath(currentFilePath).empty()) {
    printf("GetBinaryInfoConfigPath_Stub is empty");
    currentFilePath =
        "../../../../../../../../../llt/atc/opcompiler/te_fusion/st/stub/binary_stub/binary_info_config.json";
  }
  configRealPath = currentFilePath;
  return true;
}

BinaryInfoBasePtr CreateBinaryInfoPtrForSimpleKeyTest() {
  MOCKER_CPP(&te::fusion::BinaryInfoBase::GetBinaryInfoConfigPath,
             bool (te::fusion::BinaryInfoBase::*)(const std::string &, std::string &, const bool &, const std::string &)
                 const)
      .stubs()
      .will(invoke(GetBinaryInfoConfigPath_Stub));
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::ShortSocVersion)] =
      "910B";
  BinaryInfoBasePtr binaryInfoPtr = std::make_shared<BinaryInfoBase>();
  std::string configJsonPath = "";
  if (!binaryInfoPtr->ParseBinaryInfoFile(configJsonPath, false)) {
    return nullptr;
  }
  return binaryInfoPtr;
}

void CreateAbsOpInfoForSimpleKeyTest(const std::string &format, TbeOpInfoPtr &pTbeOp) {
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  TbeOpInfo opInfo("abs", "", "Abs", "AIcoreEngine");
  pTbeOp = std::make_shared<TbeOpInfo>(opInfo);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "float32", format, "x", range, true, pTbeOp, TT_REQ);
  AddOpParamToTbeOpInfoPtr({-1, -1}, "float32", format, "y", range, false, pTbeOp, TT_REQ);
  TbeOpInfoCache::Instance().tbeOpInfoMap_.clear();
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("abs", pTbeOp);
}

class ReuseTask {
 public:
  ComputeGraphPtr owner_graph;
  shared_ptr<OpBuildTask> task;
  ge::Node *node;

  ReuseTask() : owner_graph(std::make_shared<ComputeGraph>("te")) {
    uint64_t graphId = 100;
    uint64_t taskId = static_cast<uint64_t>(rand());
    uint64_t sgtThreadIndex = 300;

    std::vector<ge::Node *> teGraphNode;
    BinaryTeFusionCreateSingleNodeGraph(owner_graph, teGraphNode, false);

    std::string opName = teGraphNode[0]->GetName();
    std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

    auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
        graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
    task->buildType = FUZZILY_BUILD;

    TbeOpInfo opInfo("fill", "", "Fill", "AIcoreEngine");  // name as \stub\binary_stub\json file name
    std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
    ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
    pTbeOp->SetNode(nodePtr);
    TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

    this->task = task;
    this->node = teGraphNode[0];
  }
};

void DoTestDeterministicReuse(char *deterministicInBin, char *deterministicInOpParam, bool expectReuse) {
  ReuseTask task;

  std::string stubPath = GetCodeDir() + "/tests/engines/nn_engine/st/testcase/op_compile_adapter/stub/";
  if (te::fusion::RealPath(stubPath).empty()) {
    stubPath = "../../../../../../../../../llt/atc/opcompiler/te_fusion/ut/stub/";
  }

  nlohmann::json allBinJson;
  TeFileUtils::GetJsonValueFromJsonFile(stubPath + "binary_stub/fill.json", allBinJson);

  nlohmann::json binJson = allBinJson["binList"];

  GeneralizedResult generalizedResult;
  TeFileUtils::GetJsonValueFromJsonFile(stubPath + "binary_stub/fill_opParams.json", generalizedResult.dynamicJson);

  binJson[0]["deterministic"] = string(deterministicInBin);
  generalizedResult.dynamicJson["deterministic"] = string(deterministicInOpParam);

  bool resultIsMatch = BinaryManager::Instance().MatchOpParams(task.task, binJson, generalizedResult);
  ASSERT_EQ(resultIsMatch, expectReuse);
}

void AddOpParamToTbeOpInfoV3(std::vector<int64_t> shape, std::string dtype, std::string format, std::string name,
                             std::vector<std::pair<int64_t, int64_t>> &range, bool isInput, TbeOpInfo &op_info) {
  TbeOpParam opParam;
  std::vector<TbeOpTensor> tensors;
  TbeOpTensor tensor(name, shape, dtype, format);
  tensor.SetShapeRange(range);
  tensor.SetOriginShape(shape);
  tensor.SetOriginShapeRange(range);
  tensor.SetOriginFormat(format);

  tensors.push_back(tensor);
  opParam.SetTensors(tensors);
  if (name == "input0") {
    opParam.SetValueDepend(VALUE_DEPEND_OPTIONAL);
    opParam.SetType(TT_OPT);
  }

  if (name == "input1") {
    opParam.SetValueDepend(VALUE_DEPEND_REQUIRED);
    opParam.SetType(TT_REQ);
  }

  if (isInput) {
    op_info.AddInput(opParam);
  } else {
    op_info.AddOutput(opParam);
  }
}

void AddOpParamToTbeOpInfoV3(std::vector<int64_t> shape, std::string dtype, std::string format, std::string name,
                             const std::vector<float> &constValue, bool isInput, TbeOpInfo &op_info) {
  TbeOpParam opParam;
  std::vector<TbeOpTensor> tensors;
  TbeOpTensor tensor(name, shape, dtype, format);
  tensor.SetOriginShape(shape);
  tensor.SetOriginFormat(format);

  if (!constValue.empty()) {
    opParam.SetValueDepend(VALUE_DEPEND_OPTIONAL);
    TbeAttrValue attrValue(name, constValue);
    tensor.SetConstValue(attrValue);
  }

  tensors.push_back(tensor);
  opParam.SetTensors(tensors);

  if (isInput) {
    op_info.AddInput(opParam);
  } else {
    op_info.AddOutput(opParam);
  }
}

void TeFusionCreateSingleNodeGraph(ComputeGraphPtr graph, std::vector<ge::Node *> &teGraphNode) {
  OpDescPtr relu_op = std::make_shared<OpDesc>("matmul", "Activation");
  OpDescPtr data = std::make_shared<OpDesc>("DATA0", "Data");

  vector<int64_t> dims = {1, 2, 3, 4};
  GeShape shape(dims);

  GeTensorDesc in_desc1(shape);
  in_desc1.SetFormat(FORMAT_NCHW);
  in_desc1.SetDataType(DT_FLOAT16);
  relu_op->AddInputDesc("x", in_desc1);
  data->AddOutputDesc("x", in_desc1);

  GeTensorDesc out_desc1(shape);
  out_desc1.SetFormat(FORMAT_HWCN);
  out_desc1.SetDataType(DT_FLOAT16);
  relu_op->AddOutputDesc("y", out_desc1);

  vector<vector<int64_t>> sliceShapeAll;  // for SetSgtTensorSliceShape
  vector<int64_t> sliceShape = {1};
  sliceShapeAll.push_back(sliceShape);
  (void)ge::AttrUtils::SetListListInt(relu_op->MutableInputDesc(0), "_sgt_slice_shape", sliceShapeAll);
  (void)ge::AttrUtils::SetListListInt(relu_op->MutableInputDesc(0), "_sgt_ori_slice_shape", sliceShapeAll);

  GeTensorDesc in_desc3(shape);
  in_desc3.SetFormat(FORMAT_NCHW);
  in_desc3.SetDataType(DT_FLOAT16);
  data->AddInputDesc("z", in_desc3);

  NodePtr relu_node = graph->AddNode(relu_op);
  NodePtr data_node = graph->AddNode(data);
  GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), relu_node->GetInDataAnchor(0));

  ge::AttrUtils::SetBool(relu_node->GetOpDesc(), "_is_custom_op", false);

  teGraphNode.push_back(relu_node.get());
}

bool FindOpKernelMap(OpBuildTaskPtr &opTask) {
  auto opIter = te::fusion::TeFusionManager::GetInstance()->opKernelMap_.find(opTask->kernel);
  if (opIter == te::fusion::TeFusionManager::GetInstance()->opKernelMap_.end()) {
    printf("Task not in OpKernelMap. \r\n");
    return false;
  }

  auto &match = opIter->second;
  std::vector<OpBuildTaskPtr> &vecOpBuildTask = match.second;
  if (std::find(vecOpBuildTask.begin(), vecOpBuildTask.end(), opTask) == vecOpBuildTask.end()) {
    printf("Task not in OpKernelMap vecOpBuildTask. \r\n");
    return false;
  }
  return true;
}

bool FindOpKernelBuildingMap(OpBuildTaskPtr &opTask, bool isBuilding) {
  return true;
}

void WriteCompileInfoTojson(std::string dstRealPath) {
  nlohmann::json compileInfo;
  compileInfo["compileInfo"] = "tempcompileinfo";
  std::ofstream ofstream(dstRealPath, std::ios::out);
  try {
    if (!ofstream.is_open()) {
      std::cout << "Open file failed, file is already opened. /r/n" << std::endl;
      return;
    }

    ofstream << compileInfo.dump(4);
    ofstream.close();
  } catch (const std::exception &e) {
    std::cout << "Failed to write file. /r/n" << std::endl;
    ofstream.close();
    return;
  }
}

bool GetOpInputKeyName_stub(const ge::Node *node, std::vector<std::string> &key_name) {
  key_name.push_back("11");
  key_name.push_back("22");
  printf("Get in GetOpInputKeyName_stub. key_name size is 2.\r\n");
  return true;
}
