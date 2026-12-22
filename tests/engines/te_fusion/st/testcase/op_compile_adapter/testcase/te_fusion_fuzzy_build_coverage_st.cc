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
#include "../stub/Python_stub.h"
#include <sys/file.h>
#include <sys/stat.h>
#include <fcntl.h>
#include "ge_common/ge_common_api_types.h"

#define private public
#define protected public

#include "graph/node.h"
#include "graph/op_desc.h"
#include "graph/debug/ge_attr_define.h"
#include "tensor_engine/fusion_api.h"
#include "compile/opcompiler_fusion_manager.h"
#include "common/tbe_op_info_cache.h"
#include "common/common_utils.h"
#include "common/te_file_utils.h"
#include "graph/ge_attr_value.h"
#include "graph/ge_tensor.h"
#include "graph/utils/tensor_utils.h"
#include "graph/node.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/graph_utils.h"
#include "te_fusion_base.h"
#include "cache/te_cache_space_manager.h"
#include "python_adapter/python_api_call.h"
#include "python_adapter/python_adapter_manager.h"
#include "common/te_config_info.h"
#include "cache/te_cache_manager.h"
#include "assemble_json/te_json_assemble.h"
#include "binary/fusion_binary_info.h"
#include "binary/binary_manager.h"

namespace {  // 内部链接，避免与原 ST 文件的 helper 重复定义

using namespace std;
using namespace testing;
using namespace ge;
using namespace te;
using namespace te::fusion;
using TbeOpInfoPtr = std::shared_ptr<te::TbeOpInfo>;
class FuzzyBuildSTest : public testing::Test {
 public:
  FuzzyBuildSTest() {}

 protected:
  virtual void SetUp() {}
  virtual void TearDown() {
    GlobalMockObject::verify();
    GlobalMockObject::reset();
  }

 protected:
};

bool GenerateOFileSha256HashValue_stub(te::fusion::PythonApiCall *This, const char *binData, const size_t binSize,
                                       std::string &sha256Val) {
  sha256Val = "b97559990204d88759446ca413be0189aa572e941ff87908a658d7044ead8854";
  return true;
}

}  // namespace

TEST(FuzzyBuildUTest, CacheCompileSuccess_ST) {
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");
  ge::OpDescPtr opDescPtr = std::make_shared<ge::OpDesc>("matmul", "Matmul");
  ge::NodePtr nodeMatmul = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  std::vector<ge::Node *> teGraphNode;
  teGraphNode.push_back(nodeMatmul.get());
  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_SUCC});
  task->kernel = "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762";
  task->buildType = ACCURATELY_BUILD;
  task->kernel = "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762";
  te::fusion::OpBuildTaskResultPtr opRes = std::make_shared<te::fusion::OpBuildTaskResult>();
  opRes->graphId = graphId;
  opRes->taskId = taskId;
  opRes->result = "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762";
  opRes->preCompileRetPtr = std::make_shared<PreCompileResult>("");
  opRes->preCompileRetPtr->opPattern = "MatMul";
  opRes->compileRetPtr = nullptr;
  opRes->compile_info_key = "c775e7b757ede630cd0aa1113bd102661ab38829ca52a6422ab782862f268646";
  opRes->compile_info_str = "1234567890";
  task->opRes = opRes;

  std::map<uint64_t, te::fusion::OpBuildTaskPtr> taskIdMap;
  taskIdMap[taskId] = task;

  std::map<uint64_t, std::map<uint64_t, te::fusion::OpBuildTaskPtr>> FinishedTask;
  FinishedTask[graphId] = taskIdMap;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeFusionManager::GetInstance()->finishedTask_ = FinishedTask;
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  // make sure json file has compileInfo
  std::string cacheJson = TeCacheManager::Instance().cache_dir_path_ +
                          "/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  opRes->jsonFilePath = cacheJson;
  res = WaitAllFinished(graphId, tasks);
  EXPECT_EQ(res, true);

  std::string jsonFilePath;
  res = false;
  (void)ge::AttrUtils::GetStr(opDescPtr, "json_file_path", jsonFilePath);
  if (!jsonFilePath.empty()) {
    std::string path1 = te::fusion::RealPath(jsonFilePath);
    std::string path2 = te::fusion::RealPath(
        currentFilePath +
        "/disk_cache/kernel_meta/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json");
    if (path1 == path2) {
      res = true;
    }
  }
  EXPECT_EQ(res, true);

  std::string compile_info_str;
  (void)ge::AttrUtils::GetStr(opDescPtr, "compile_info_json", compile_info_str);
  EXPECT_EQ(compile_info_str, "1234567890");

  std::string compile_info_key;
  (void)ge::AttrUtils::GetStr(opDescPtr, "compile_info_key", compile_info_key);
  EXPECT_EQ(compile_info_key, "c775e7b757ede630cd0aa1113bd102661ab38829ca52a6422ab782862f268646");
}

TEST(FuzzyBuildUTest, CacheFuzzyCompileSuccessUt_ST) {
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");
  ge::OpDescPtr opDescPtr = std::make_shared<ge::OpDesc>("matmul", "Matmul");
  ge::NodePtr nodeMatmul = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  std::vector<ge::Node *> teGraphNode;
  teGraphNode.push_back(nodeMatmul.get());

  std::string opName = nodeMatmul->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  std::vector<std::pair<int64_t, int64_t>> range1 = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input1", range1, true, opInfo);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_SUCC});
  task->kernel = "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762";

  task->buildType = FUZZILY_BUILD;
  task->newCompile = true;
  task->kernel = "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762";
  te::fusion::OpBuildTaskResultPtr opRes = std::make_shared<te::fusion::OpBuildTaskResult>();
  opRes->graphId = graphId;
  opRes->taskId = taskId;
  opRes->result = "te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762";
  task->opRes = opRes;

  std::map<uint64_t, te::fusion::OpBuildTaskPtr> taskIdMap;
  taskIdMap[taskId] = task;

  std::map<uint64_t, std::map<uint64_t, te::fusion::OpBuildTaskPtr>> FinishedTask;
  FinishedTask[graphId] = taskIdMap;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeFusionManager::GetInstance()->finishedTask_ = FinishedTask;
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  std::string jsonFile = currentFilePath + "/kernel_meta/" + task->kernel + ".json";
  (void)GetJsonFromJsonFile(jsonFile, task->supportInfoJson);

  // make sure json file has compileInfo
  std::string cacheJson = TeCacheManager::Instance().cache_dir_path_ +
                          "/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  nlohmann::json jsonInfo;
  (void)GetJsonFromJsonFile(cacheJson, jsonInfo);
  jsonInfo["compileInfo"] = "1234567890";
  (void)WriteToJsonFile(cacheJson, jsonInfo);

  opRes->jsonFilePath = cacheJson;

  res = WaitAllFinished(graphId, tasks);
  EXPECT_EQ(res, true);

  GlobalMockObject::verify();

  std::string jsonFilePath;
  res = false;
  (void)ge::AttrUtils::GetStr(opDescPtr, "json_file_path", jsonFilePath);
  if (!jsonFilePath.empty()) {
    std::string path1 = te::fusion::RealPath(jsonFilePath);
    std::string path2 = te::fusion::RealPath(
        currentFilePath +
        "/disk_cache/kernel_meta/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json");
    if (path1 == path2) {
      res = true;
    }

    EXPECT_EQ(res, true);
    printf("path1=%s, path2=%s", path1.c_str(), path2.c_str());
  } else {
    printf("jsonFilePath is empty!");
  }
}

TEST(FuzzyBuildUTest, FuzzyBuildFindCacheUt_ST) {
  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = FUZZILY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";

  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string jsonPath =
      currentFilePath + "/kernel_meta/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  std::string dstPath = TeCacheManager::Instance().cache_dir_path_ + "/te_Activation_success.json";
  te::fusion::TeFileUtils::CopyFileToNewPath(jsonPath, dstPath);
  std::string dstRealPath = te::fusion::RealPath(dstPath);
  EXPECT_EQ(dstRealPath.empty(), false);

  std::string strategy;
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  EXPECT_EQ(res, OP_BUILD_SUCC);
  res = FindOpKernelBuildingMap(task, false);
  EXPECT_EQ(res, true);
  res = FindOpKernelMap(task);
  GlobalMockObject::verify();

  // manually del cache json file
  te::fusion::TeFileUtils::DeleteFile(dstPath);
}

TEST(FuzzyBuildUTest, FuzzyBuildCompileLockFailUt_ST) {
  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = FUZZILY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";

  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  // fcntl can not manually create build lock file, so this case will lock and run
  std::string lockFile =
      te::fusion::TeConfigInfo::Instance().GetDebugDir() + "/kernel_meta/kernel_meta_temp/te_Activation_success.lock";

  std::string strategy;
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  EXPECT_EQ(res, OP_BUILD_SUCC);

  // check task pending
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_FAIL);
  res = FindOpKernelBuildingMap(task, false);
  EXPECT_EQ(res, true);
  res = FindOpKernelMap(task);
  EXPECT_EQ(res, false);
  // manually release lock
  te::fusion::TeFileUtils::DeleteFile(lockFile);
}

TEST(FuzzyBuildUTest, FuzzyBuildFindNoCacheCompileUt_ST) {
  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = FUZZILY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";

  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string strategy;
  task->sgt_slice_shape_index = 0;  // for SetSgtTensorSliceShape
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  EXPECT_EQ(res, OP_BUILD_SUCC);

  res = FindOpKernelBuildingMap(task, true);
  EXPECT_EQ(res, true);
  res = FindOpKernelMap(task);
  EXPECT_EQ(res, false);

  // check build lock, lock file exist
  std::string lockFile =
      te::fusion::TeConfigInfo::Instance().GetDebugDir() + "/kernel_meta/kernel_meta_temp_test_id/.lock";
  std::string lockFilePath = te::fusion::RealPath(lockFile);
  EXPECT_EQ(lockFilePath.empty(), true);
  FILE *fp = te::fusion::TeFusionManager::GetInstance()->FindLockFpHandle(task->kernel);
  if (fp == nullptr) {
    printf("Lock file handle is null.");
    return;
  }
  (void)TeFileUtils::IsFileFcntlLock(fileno(fp));
  // manually release lock
  te::fusion::TeFileUtils::DeleteFile(lockFilePath);
}

TEST(FuzzyBuildUTest, FuzzyBuildFindNoCacheOriShapeRangeCompileUt_ST) {
  TbeOpInfoCache::Instance().secondTbeOpInfoMap_.clear();
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = FUZZILY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";

  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("fill", "", "Fill", "AIcoreEngine");  // unlimited range
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, false, opInfo);
  (void)opInfo.SetOptions(options);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string strategy;
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  EXPECT_EQ(res, OP_BUILD_SUCC);

  std::string lockFile =
      te::fusion::TeConfigInfo::Instance().GetDebugDir() + "/kernel_meta/kernel_meta_temp_test_id/.lock";
  std::string lockFilePath = te::fusion::RealPath(lockFile);
  EXPECT_EQ(lockFilePath.empty(), true);
  // manually release lock
  te::fusion::TeFileUtils::DeleteFile(lockFilePath);
}

TEST(FuzzyBuildUTest, DynamicShapeAccurateBuildReuseFuzzyCacheMatchUt_ST) {
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  (void)ge::AttrUtils::SetBool(teGraphNode[0]->GetOpDesc(), "support_dynamicshape", true);

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = ACCURATELY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";

  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string jsonPath =
      currentFilePath + "/kernel_meta/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  std::string dstPath = TeCacheManager::Instance().cache_dir_path_ + "/te_Activation_success.json";
  te::fusion::TeFileUtils::CopyFileToNewPath(jsonPath, dstPath);
  std::string dstRealPath = te::fusion::RealPath(dstPath);
  EXPECT_EQ(dstRealPath.empty(), false);
  WriteCompileInfoTojson(dstRealPath);
  std::string strategy;
  task->kernel = "te_Activation_success";
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  EXPECT_EQ(res, OP_BUILD_SUCC);
  res = FindOpKernelBuildingMap(task, false);
  EXPECT_EQ(res, true);
  res = FindOpKernelMap(task);

  GlobalMockObject::verify();

  // manually del cache json file
  te::fusion::TeFileUtils::DeleteFile(dstPath);
}

TEST(FuzzyBuildUTest, DynamicShapeAccurateBuildReuseFuzzyCacheMatchNotHighPerformaceUt_ST) {
  TeCacheSpaceManager fusion_serial = TeCacheSpaceManager::Instance();
  MOCKER_CPP(&te::fusion::PythonApiCall::GetBinFileSha256Value,
             bool (te::fusion::PythonApiCall::*)(const char *binData, const size_t, std::string &res) const)
      .stubs()
      .will(invoke(GenerateOFileSha256HashValue_stub));
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  (void)ge::AttrUtils::SetBool(teGraphNode[0]->GetOpDesc(), "support_dynamicshape", true);

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = ACCURATELY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";

  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string jsonPath =
      currentFilePath + "/kernel_meta/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  std::string dstPath = TeCacheManager::Instance().cache_dir_path_ + "/te_Activation_success.json";
  te::fusion::TeFileUtils::CopyFileToNewPath(jsonPath, dstPath);
  std::string dstRealPath = te::fusion::RealPath(dstPath);
  EXPECT_EQ(dstRealPath.empty(), false);

  std::string strategy;
  task->kernel = "te_Activation_success";
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  printf("End of BuildTbeOp[%s]!!!!!\r\n", opName.c_str());
  // no resuse cache, continue to accurate build
  EXPECT_EQ(res, OP_BUILD_SUCC);

  // check task SUCC
  // check task in opKernelBuildingMap_ and OpKernelMap
  res = FindOpKernelMap(task);

  GlobalMockObject::verify();

  // manually del cache json file
  te::fusion::TeFileUtils::DeleteFile(dstPath);
}

TEST(FuzzyBuildUTest, DynamicShapeAccurateBuildReuseFuzzyCacheNoMatchUt_ST) {
  TeCacheSpaceManager fusion_serial = TeCacheSpaceManager::Instance();
  MOCKER_CPP(&te::fusion::PythonApiCall::GetBinFileSha256Value,
             bool (te::fusion::PythonApiCall::*)(const char *binData, const size_t, std::string &res) const)
      .stubs()
      .will(invoke(GenerateOFileSha256HashValue_stub));
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  (void)ge::AttrUtils::SetBool(teGraphNode[0]->GetOpDesc(), "support_dynamicshape", true);

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = ACCURATELY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);

  TbeOpInfo opInfo1("add", "", "Add", "AIcoreEngine");
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo1);
  (void)opInfo1.SetOptions(options);
  opInfo1.SetNode(nodePtr);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));

  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string jsonPath =
      currentFilePath + "/kernel_meta/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  std::string dstPath = TeCacheManager::Instance().cache_dir_path_ + "/te_Activation_success.json";
  te::fusion::TeFileUtils::CopyFileToNewPath(jsonPath, dstPath);
  std::string dstRealPath = te::fusion::RealPath(dstPath);
  EXPECT_EQ(dstRealPath.empty(), false);

  std::string strategy;
  task->kernel = "te_Activation_success";
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  printf("End of BuildTbeOp[%s]!!!!!\r\n", opName.c_str());
  // no resuse cache, continue to accurate build
  EXPECT_EQ(res, OP_BUILD_SUCC);
  // check task SUCC
  // check task in opKernelBuildingMap_ and OpKernelMap
  res = FindOpKernelMap(task);

  GlobalMockObject::verify();

  // manually del cache json file
  te::fusion::TeFileUtils::DeleteFile(dstPath);
}

TEST(FuzzyBuildUTest, DynamicShapeAccurateBuildReuseFuzzyCacheConditionDynamicFailUt_ST) {
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = ACCURATELY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  opInfo.SetNode(nodePtr);

  TbeOpInfo opInfo1("add", "", "Add", "AIcoreEngine");
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo1);
  (void)opInfo1.SetOptions(options);
  opInfo1.SetNode(nodePtr);

  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string strategy;
  task->kernel = "te_Activation_success";
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  printf("End of BuildTbeOp[%s]!!!!!\r\n", opName.c_str());
  // no resuse cache, continue to accurate build
  EXPECT_EQ(res, OP_BUILD_SUCC);
}

TEST(FuzzyBuildUTest, DynamicShapeAccurateBuildReuseFuzzyCacheConditionCacheFailUt_ST) {
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = ACCURATELY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Disable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  opInfo.SetNode(nodePtr);
  TbeOpInfo opInfo1("add", "", "Add", "AIcoreEngine");
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo1);
  (void)opInfo1.SetOptions(options);
  opInfo.SetNode(nodePtr);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string strategy;
  task->kernel = "te_Activation_success";
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  printf("End of BuildTbeOp[%s]!!!!!\r\n", opName.c_str());
  // no resuse cache, continue to accurate build
  EXPECT_EQ(res, OP_BUILD_SUCC);
}

TEST(FuzzyBuildUTest, AutoFusionBuildUt_ST) {
  bool res = false;
  uint64_t graphId = 100;
  uint64_t taskId = static_cast<uint64_t>(rand());
  uint64_t sgtThreadIndex = 300;
  vector<FinComTask> tasks;
  ComputeGraphPtr owner_graph = std::make_shared<ComputeGraph>("te");

  std::vector<ge::Node *> teGraphNode;
  TeFusionCreateSingleNodeGraph(owner_graph, teGraphNode);
  (void)ge::AttrUtils::SetBool(teGraphNode[0]->GetOpDesc(), ONLY_FUSION_CHECK, true);

  std::string opName = teGraphNode[0]->GetName();
  printf("op_name is %s \r\n", opName.c_str());

  std::shared_ptr<ge::OpDesc> opDescPtr = std::make_shared<ge::OpDesc>(teGraphNode[0]->GetName(), "");

  auto task = std::make_shared<te::fusion::OpBuildTask>(te::fusion::OpBuildTask{
      graphId, taskId, sgtThreadIndex, teGraphNode, opDescPtr, te::fusion::OP_TASK_STATUS::OP_TASK_PENDING});
  task->buildType = FUZZILY_BUILD;

  std::string currentFilePath = GetCodeDir() + "/tests/engines/nn_engine/ut/testcase/op_compile_adapter";
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  te::fusion::TeConfigInfo::Instance().debugDirs_.push(currentFilePath + "/kernel_meta");
  te::fusion::TeConfigInfo::Instance().kernelMetaParentDir_ = currentFilePath;
  TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Enable;
  TeCacheManager::Instance().cache_dir_path_ = currentFilePath + "/disk_cache/kernel_meta";
  TeConfigInfo::Instance().config_str_item_vec_[static_cast<size_t>(TeConfigInfo::ConfigStrItem::SocVersion)] =
      "../disk_cache/kernel_meta";

  map<std::string, string> options = {{ge::OP_COMPILER_CACHE_DIR, currentFilePath},
                                      {ge::OP_COMPILER_CACHE_MODE, COMPILE_CACHE_MODE_ENABLE}};
  TbeOpInfo opInfo("add", "", "Add", "AIcoreEngine");
  std::vector<std::pair<int64_t, int64_t>> range = {{1, 10}, {1, 10}};
  AddOpParamToTbeOpInfo({1, 2}, "int64", opName, "input0", range, true, opInfo);
  (void)opInfo.SetOptions(options);
  std::shared_ptr<TbeOpInfo> pTbeOp(new (std::nothrow) TbeOpInfo(opInfo));
  ge::NodePtr nodePtr = std::make_shared<ge::Node>(opDescPtr, owner_graph);
  pTbeOp->SetNode(nodePtr);
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(opName, pTbeOp);

  std::string jsonPath =
      currentFilePath + "/kernel_meta/te_matmul_2ac1b9067af400eb161d75ccd6c6ca71bed7b97750d79c4476fb65ac9bedd762.json";
  std::string dstPath = TeCacheManager::Instance().cache_dir_path_ + "/te_Activation_success.json";
  te::fusion::TeFileUtils::CopyFileToNewPath(jsonPath, dstPath);
  std::string dstRealPath = te::fusion::RealPath(dstPath);
  EXPECT_EQ(dstRealPath.empty(), false);

  std::string strategy;
  res = te::fusion::TeFusionManager::GetInstance()->BuildTbeOp(task, strategy);
  // check task not in opKernelBuildingMap_ and OpKernelMap
  res = FindOpKernelBuildingMap(task, false);

  GlobalMockObject::verify();
  // manually del cache json file
  te::fusion::TeFileUtils::DeleteFile(dstPath);
}
