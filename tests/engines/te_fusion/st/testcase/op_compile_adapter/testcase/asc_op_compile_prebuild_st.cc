/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include "Python_stub.h"
#include "te_llt_utils.h"

#define protected public
#include "graph/node.h"
#include "graph/op_desc.h"
#include "graph/utils/graph_utils.h"
#undef protected

#define private public
#include "common/te_config_info.h"
#include "cache/te_cache_manager.h"
#include "compile/te_compile_task_cache.h"
#include "compile/prebuild_manager.h"
#include "python_adapter/python_adapter_manager.h"
#undef private
#include "assemble_json/te_json_assemble.h"
#include "common/tbe_op_info_cache.h"
#include "compile/opcompiler_fusion_manager.h"
#include "graph/utils/attr_utils.h"
#include "inc/te_fusion_util_constants.h"

namespace te {
namespace fusion {
namespace {

ge::NodePtr AddNode(const ge::ComputeGraphPtr &graph, const std::string &name) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>(name, "Add");
  return graph->AddNode(opDesc);
}

TbeOpInfoPtr MakeOpInfo(const std::string &name) {
  return std::make_shared<TbeOpInfo>(name, "module", "Add", "AiCore");
}

}  // namespace

class AscPrebuildGraphST : public testing::Test {
 protected:
  void SetUp() override {
    InitPyHandleStub();
    TeConfigInfo::Instance().isOpCompileDisabled_ = false;
    TeCacheManager::Instance().cache_mode_ = CompileCacheMode::Disable;
    savedTasks_.swap(TeCompileTaskCache::Instance().opPatternMap_);
    ASSERT_TRUE(PythonAdapterManager::Instance().Initialize());
  }

  void TearDown() override {
    TeCompileTaskCache::Instance().opPatternMap_.swap(savedTasks_);
    TbeOpInfoCache::Instance().FinalizeSessionInfo("st_chain_");
    TeConfigInfo::Instance().isOpCompileDisabled_ = disabled_;
    TeCacheManager::Instance().cache_mode_ = mode_;
    PythonApiCall::Instance().SetL1SpaceSize(l1Size_);
    InitPyHandleStub();
    if (!initialized_) {
      EXPECT_TRUE(PythonAdapterManager::Instance().Finalize());
    }
  }

  TbeOpInfoPtr Connect(const ge::NodePtr &source, const std::string &type) {
    auto desc = std::make_shared<ge::OpDesc>("st_chain_" + type, type);
    ge::AttrUtils::SetStr(desc, ATTR_NAME_OP_PATTERN, "ElemWise");
    desc->AddInputDesc(tensor_);
    desc->AddOutputDesc(tensor_);
    auto node = graph_->AddNode(desc);
    EXPECT_EQ(ge::GraphUtils::AddEdge(source->GetOutDataAnchor(0), node->GetInDataAnchor(0)), ge::GRAPH_SUCCESS);
    auto info = std::make_shared<TbeOpInfo>(node->GetName(), "impl", type, "AiCore");
    info->SetNode(node);
    info->AddInput(TbeOpParam(TT_REQ, {TbeOpTensor("x", {2, 16}, "float16", "ND", ATTR_SHAPE_LIST)}));
    info->AddOutput(TbeOpParam(TT_REQ, {TbeOpTensor("y", {2, 16}, "float16", "ND", ATTR_SHAPE_LIST)}));
    TbeOpInfoCache::Instance().UpdateTbeOpInfo(node->GetName(), info);
    return info;
  }

  const bool initialized_ = PythonAdapterManager::Instance().isInit_;
  const bool disabled_ = TeConfigInfo::Instance().isOpCompileDisabled_;
  static constexpr uint64_t kGraphId = 8U;
  const CompileCacheMode mode_ = TeCacheManager::Instance().cache_mode_;
  const int64_t l1Size_ = PythonApiCall::Instance().GetL1SpaceSize();
  decltype(TeCompileTaskCache::Instance().opPatternMap_) savedTasks_;
  ge::ComputeGraphPtr graph_ = std::make_shared<ge::ComputeGraph>("st_prebuild");
  ge::GeTensorDesc tensor_{ge::GeShape({2, 16}), ge::FORMAT_ND, ge::DT_FLOAT16};
};

// 在 Data → Relu → Abs 图上派发预编译，回读结果后校验融合编译仍能识别内部连边。
TEST_F(AscPrebuildGraphST, prebuild_completion_preserves_fusion_connections) {
  auto data = std::make_shared<ge::OpDesc>("st_input", "Data");
  data->AddOutputDesc(tensor_);
  auto relu = Connect(graph_->AddNode(data), "Relu");
  auto abs = Connect(relu->GetNode(), "Abs");
  relu->SetNeedPreCompile(true);
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = kGraphId;
  task->taskId = 8;
  task->opNodes = {relu->GetNode().get()};
  task->pPrebuildOp = relu.get();
  ASSERT_TRUE(PreBuildManager::GetInstance().DoPrebuildOp(task));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_PENDING);
  EXPECT_EQ(task->kernel.find("te_relu_"), 0U);
  EXPECT_EQ(nlohmann::json::parse(task->jsonStr).at("fusion_op_name"), task->kernel);
  HandleManager::Instance().TE_PyList_Size = PyList_Size_1_Stub;
  std::vector<OpBuildTaskResultPtr> results;
  ASSERT_TRUE(PythonAdapterManager::Instance().GetFinishedCompilationTask(kGraphId, results));
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results[0]->graphId, task->graphId);
  EXPECT_EQ(results[0]->taskId, task->taskId);
  ASSERT_TRUE(TeFusionManager::SetPreBuildResult(task, results[0]));
  EXPECT_EQ(relu->GetPattern(), "Opaque");
  EXPECT_EQ(relu->GetOpCoreType(), "AiCore");

  std::string encoded;
  std::string kernel;
  ASSERT_TRUE(
      TeJsonAssemble::GenerateJsonAndKernelName({relu->GetNode().get(), abs->GetNode().get()}, true, encoded, kernel));
  const auto ops = nlohmann::json::parse(encoded).at("op_list");
  ASSERT_EQ(ops.size(), 3U);
  EXPECT_EQ(ops.at(0).at("type"), "Data");
  EXPECT_EQ(ops.at(1).at("type"), "Relu");
  EXPECT_EQ(ops.at(2).at("type"), "Abs");
  EXPECT_EQ(ops.at(2).at("input_desc").at(0).at("name"), ops.at(1).at("output_desc").at(0).at("name"));
  EXPECT_EQ(kernel.find("te_fused_op_relu_abs_"), 0U);
}

TEST(AscPrebuildST, can_reuse_prebuild_cache_miss) {
  TeCompileTaskCache::Instance().opPatternMap_.clear();
  auto opInfo = MakeOpInfo("miss");
  auto task = std::make_shared<OpBuildTask>();
  OpBuildTaskResultPtr opRes;
  EXPECT_FALSE(PreBuildManager::CanReusePreBuildCache(opInfo, task, opRes));
}

TEST(AscPrebuildST, can_reuse_prebuild_cache_miss_support_info) {
  TeCompileTaskCache::Instance().opPatternMap_.clear();
  auto opInfo = MakeOpInfo("miss_support");
  auto running = std::make_shared<OpBuildTask>();
  running->kernel = "running_kernel";
  TeCompileTaskCache::Instance().SetOpPreBuildTask(opInfo, running);

  auto task = std::make_shared<OpBuildTask>();
  task->missSupportInfo = "incremental";
  OpBuildTaskResultPtr opRes;
  EXPECT_FALSE(PreBuildManager::CanReusePreBuildCache(opInfo, task, opRes));
  TeCompileTaskCache::Instance().opPatternMap_.clear();
}

TEST(AscPrebuildST, can_reuse_prebuild_cache_running) {
  TeCompileTaskCache::Instance().opPatternMap_.clear();
  auto opInfo = MakeOpInfo("running");
  auto running = std::make_shared<OpBuildTask>();
  running->kernel = "running_kernel";
  TeCompileTaskCache::Instance().SetOpPreBuildTask(opInfo, running);

  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 2;
  OpBuildTaskResultPtr opRes;
  EXPECT_TRUE(PreBuildManager::CanReusePreBuildCache(opInfo, task, opRes));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_PENDING);
  EXPECT_EQ(task->kernel, "running_kernel");
  TeCompileTaskCache::Instance().opPatternMap_.clear();
}

TEST(AscPrebuildST, can_reuse_prebuild_cache_completed_success) {
  TeCompileTaskCache::Instance().opPatternMap_.clear();
  auto opInfo = MakeOpInfo("completed");
  auto result = std::make_shared<OpBuildTaskResult>();
  result->statusCode = 0;
  result->result = "success";
  TeCompileTaskCache::Instance().opPatternMap_[opInfo] = std::make_pair(result, std::vector<OpBuildTaskPtr>());

  auto task = std::make_shared<OpBuildTask>();
  OpBuildTaskResultPtr opRes;
  EXPECT_TRUE(PreBuildManager::CanReusePreBuildCache(opInfo, task, opRes));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_SUCC);
  EXPECT_EQ(opRes, result);
  TeCompileTaskCache::Instance().opPatternMap_.clear();
}

TEST(AscPrebuildST, can_reuse_prebuild_cache_completed_failed) {
  TeCompileTaskCache::Instance().opPatternMap_.clear();
  auto opInfo = MakeOpInfo("completed_fail");
  auto result = std::make_shared<OpBuildTaskResult>();
  result->statusCode = 1;
  TeCompileTaskCache::Instance().opPatternMap_[opInfo] = std::make_pair(result, std::vector<OpBuildTaskPtr>());

  auto task = std::make_shared<OpBuildTask>();
  OpBuildTaskResultPtr opRes;
  EXPECT_TRUE(PreBuildManager::CanReusePreBuildCache(opInfo, task, opRes));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_FAIL);
  TeCompileTaskCache::Instance().opPatternMap_.clear();
}

TEST(AscPrebuildST, can_reuse_prebuild_disk_cache_no_node) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(PreBuildManager::CanReusePreBuildDiskCache(task));
}

TEST(AscPrebuildST, can_reuse_prebuild_disk_cache_disabled) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g1");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());

  auto &cacheMgr = TeCacheManager::Instance();
  const auto savedMode = cacheMgr.cache_mode_;
  cacheMgr.cache_mode_ = CompileCacheMode::Disable;
  EXPECT_FALSE(PreBuildManager::CanReusePreBuildDiskCache(task));
  cacheMgr.cache_mode_ = savedMode;
}

TEST(AscPrebuildST, can_reuse_prebuild_disk_cache_hit) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g2");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());
  task->kernel = "cached_kernel";

  auto &cacheMgr = TeCacheManager::Instance();
  const auto savedMode = cacheMgr.cache_mode_;
  cacheMgr.cache_mode_ = CompileCacheMode::Enable;
  auto preRet = std::make_shared<PreCompileResult>("Opaque");
  cacheMgr.SetPreCompileResultIntoCacheMap("cached_kernel", preRet);

  EXPECT_TRUE(PreBuildManager::CanReusePreBuildDiskCache(task));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_SUCC);
  EXPECT_EQ(task->opRes->preCompileRetPtr, preRet);

  cacheMgr.precompile_ret_cache_map_.clear();
  cacheMgr.cache_mode_ = savedMode;
}

TEST(AscPrebuildST, need_skip_prebuild_prebuild_pattern) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g3");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());

  TbeOpInfo opInfo("n_pattern", "module", "Add", "AiCore");
  opInfo.SetNeedPreCompile(false);
  opInfo.SetPrebuildPattern("custom_pattern");

  EXPECT_TRUE(PreBuildManager::NeedSkipPrebuild(task, opInfo));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_SUCC);
  EXPECT_EQ(task->opRes->preCompileRetPtr->opPattern, "custom_pattern");
}

TEST(AscPrebuildST, need_skip_prebuild_ub_fusion_disabled) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g4");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());

  TbeOpInfo opInfo("n_ub", "module", "Add", "AiCore");
  opInfo.SetNeedPreCompile(true);
  auto &cfg = TeConfigInfo::Instance();
  const bool savedOpCompile = cfg.isOpCompileDisabled_;
  const bool savedUbFusion = cfg.isUbFusionDisabled_;
  cfg.isOpCompileDisabled_ = true;
  cfg.isUbFusionDisabled_ = true;

  EXPECT_TRUE(PreBuildManager::NeedSkipPrebuild(task, opInfo));
  EXPECT_EQ(task->opRes->preCompileRetPtr->coreType, "AiCore");

  cfg.isOpCompileDisabled_ = savedOpCompile;
  cfg.isUbFusionDisabled_ = savedUbFusion;
}

TEST(AscPrebuildST, need_skip_prebuild_single_op_scene) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g5");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());

  TbeOpInfo opInfo("n_single", "module", "Add", "AiCore");
  opInfo.SetNeedPreCompile(false);
  opInfo.SetSingleOpSceneFlag(true);
  auto &cfg = TeConfigInfo::Instance();
  const bool savedUbFusion = cfg.isUbFusionDisabled_;
  cfg.isUbFusionDisabled_ = false;

  EXPECT_TRUE(PreBuildManager::NeedSkipPrebuild(task, opInfo));
  EXPECT_EQ(task->opRes->preCompileRetPtr->opPattern, "Opaque");

  cfg.isUbFusionDisabled_ = savedUbFusion;
}

TEST(AscPrebuildST, need_skip_prebuild_default) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g6");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());

  TbeOpInfo opInfo("n_default", "module", "Add", "AiCore");
  opInfo.SetNeedPreCompile(true);
  opInfo.SetPrebuildPattern("");
  opInfo.SetSingleOpSceneFlag(false);
  auto &cfg = TeConfigInfo::Instance();
  const bool savedOpCompile = cfg.isOpCompileDisabled_;
  const bool savedUbFusion = cfg.isUbFusionDisabled_;
  cfg.isOpCompileDisabled_ = false;
  cfg.isUbFusionDisabled_ = false;

  auto &cacheMgr = TeCacheManager::Instance();
  const auto savedMode = cacheMgr.cache_mode_;
  cacheMgr.cache_mode_ = CompileCacheMode::Disable;

  EXPECT_FALSE(PreBuildManager::NeedSkipPrebuild(task, opInfo));

  cacheMgr.cache_mode_ = savedMode;
  cfg.isOpCompileDisabled_ = savedOpCompile;
  cfg.isUbFusionDisabled_ = savedUbFusion;
}

TEST(AscPrebuildST, need_skip_prebuild_disk_cache) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g7");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());
  task->kernel = "cached_kernel";

  TbeOpInfo opInfo("n_disk", "module", "Add", "AiCore");
  opInfo.SetNeedPreCompile(true);
  opInfo.SetPrebuildPattern("");
  opInfo.SetSingleOpSceneFlag(false);
  auto &cfg = TeConfigInfo::Instance();
  const bool savedOpCompile = cfg.isOpCompileDisabled_;
  const bool savedUbFusion = cfg.isUbFusionDisabled_;
  cfg.isOpCompileDisabled_ = false;
  cfg.isUbFusionDisabled_ = false;

  auto &cacheMgr = TeCacheManager::Instance();
  const auto savedMode = cacheMgr.cache_mode_;
  cacheMgr.cache_mode_ = CompileCacheMode::Enable;
  auto preRet = std::make_shared<PreCompileResult>("Opaque");
  cacheMgr.SetPreCompileResultIntoCacheMap("cached_kernel", preRet);

  EXPECT_TRUE(PreBuildManager::NeedSkipPrebuild(task, opInfo));

  cacheMgr.precompile_ret_cache_map_.clear();
  cacheMgr.cache_mode_ = savedMode;
  cfg.isOpCompileDisabled_ = savedOpCompile;
  cfg.isUbFusionDisabled_ = savedUbFusion;
}

TEST(AscPrebuildST, can_reuse_prebuild_disk_cache_not_found) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("prebuild_g8");
  ge::NodePtr node = AddNode(graph, "node");
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(node.get());
  task->kernel = "missing_kernel";

  auto &cacheMgr = TeCacheManager::Instance();
  const auto savedMode = cacheMgr.cache_mode_;
  cacheMgr.cache_mode_ = CompileCacheMode::Enable;
  cacheMgr.precompile_ret_cache_map_.clear();

  EXPECT_FALSE(PreBuildManager::CanReusePreBuildDiskCache(task));

  cacheMgr.cache_mode_ = savedMode;
}

TEST(AscPrebuildST, set_prebuild_targets_to_ctx) {
  PyObject dummyDict;
  PyObject *contextDict = &dummyDict;
  TeConfigInfo &cfg = TeConfigInfo::Instance();
  const bool savedOpCompile = cfg.isOpCompileDisabled_;
  const bool savedUbFusion = cfg.isUbFusionDisabled_;

  // neither coreType nor pattern fixed
  cfg.isOpCompileDisabled_ = false;
  cfg.isUbFusionDisabled_ = false;
  TbeOpInfo op1("t1", "module", "Add", "AiCore");
  op1.SetNeedPreCompile(true);
  op1.SetPrebuildPattern("");
  EXPECT_TRUE(PreBuildManager::SetPrebuildTargetsToCtx(op1, contextDict));

  // coreType fixed, pattern not fixed
  cfg.isOpCompileDisabled_ = true;
  cfg.isUbFusionDisabled_ = false;
  TbeOpInfo op2("t2", "module", "Add", "AiCore");
  op2.SetNeedPreCompile(true);
  op2.SetPrebuildPattern("");
  EXPECT_TRUE(PreBuildManager::SetPrebuildTargetsToCtx(op2, contextDict));

  // coreType not fixed, pattern fixed
  cfg.isOpCompileDisabled_ = false;
  cfg.isUbFusionDisabled_ = false;
  TbeOpInfo op3("t3", "module", "Add", "AiCore");
  op3.SetNeedPreCompile(true);
  op3.SetPrebuildPattern("custom_pattern");
  EXPECT_TRUE(PreBuildManager::SetPrebuildTargetsToCtx(op3, contextDict));

  // both fixed
  cfg.isOpCompileDisabled_ = true;
  cfg.isUbFusionDisabled_ = true;
  TbeOpInfo op4("t4", "module", "Add", "AiCore");
  op4.SetNeedPreCompile(true);
  op4.SetPrebuildPattern("");
  EXPECT_TRUE(PreBuildManager::SetPrebuildTargetsToCtx(op4, contextDict));

  cfg.isOpCompileDisabled_ = savedOpCompile;
  cfg.isUbFusionDisabled_ = savedUbFusion;
}

}  // namespace fusion
}  // namespace te
