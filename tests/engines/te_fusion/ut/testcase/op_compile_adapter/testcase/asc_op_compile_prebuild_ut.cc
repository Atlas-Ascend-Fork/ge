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
#include "te_llt_utils.h"
#include "common/tbe_op_info_cache.h"
#include "python_adapter/python_adapter_manager.h"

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
#undef private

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

TEST(AscPrebuildUT, completed_prebuild_reuses_pattern_and_core_without_dispatch) {
  auto graph = std::make_shared<ge::ComputeGraph>("prebuild_graph");
  auto node = AddNode(graph, "prebuild_add");
  ASSERT_NE(node, nullptr);
  auto info = MakeOpInfo(node->GetName());
  info->SetNode(node);
  info->SetNeedPreCompile(true);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {node.get()};
  task->pPrebuildOp = info.get();
  task->kernel = "ut_prebuild_add_first_pre";
  InitPyHandleStub();
  auto &adapter = PythonAdapterManager::Instance();
  ASSERT_TRUE(adapter.Initialize());
  auto &cache = TeCompileTaskCache::Instance();
  auto &config = TeConfigInfo::Instance();
  const bool disabled = config.isOpCompileDisabled_;
  config.isOpCompileDisabled_ = false;
  auto saved = std::move(cache.opPatternMap_);
  cache.opPatternMap_.clear();
  auto &manager = PreBuildManager::GetInstance();
  EXPECT_TRUE(manager.DoPrebuildOp(task));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_PENDING);
  auto *entry = cache.GetOpBuildTaskPair(info);
  EXPECT_NE(entry, nullptr);
  if (entry != nullptr) {
    auto result = std::make_shared<OpBuildTaskResult>();
    result->statusCode = 0;
    result->preCompileRetPtr = std::make_shared<PreCompileResult>("ElemWise");
    result->preCompileRetPtr->coreType = "VectorCore";
    entry->first = result;
    entry->second.clear();
    auto next = std::make_shared<OpBuildTask>();
    next->opNodes = {node.get()};
    next->pPrebuildOp = info.get();
    next->kernel = task->kernel;
    EXPECT_TRUE(manager.DoPrebuildOp(next));
    EXPECT_EQ(next->status, OP_TASK_STATUS::OP_TASK_SUCC);
    EXPECT_EQ(next->opRes, result);
    EXPECT_EQ(info->GetPattern(), "ElemWise");
    EXPECT_EQ(info->GetOpCoreType(), "VectorCore");
    EXPECT_TRUE(entry->second.empty());
  }
  cache.opPatternMap_ = std::move(saved);
  config.isOpCompileDisabled_ = disabled;
  TbeOpInfoCache::Instance().FinalizeSessionInfo(node->GetName());
  EXPECT_TRUE(adapter.Finalize());
}

TEST(AscPrebuildUT, can_reuse_prebuild_cache_miss) {
  TeCompileTaskCache::Instance().opPatternMap_.clear();
  auto opInfo = MakeOpInfo("miss");
  auto task = std::make_shared<OpBuildTask>();
  OpBuildTaskResultPtr opRes;
  EXPECT_FALSE(PreBuildManager::CanReusePreBuildCache(opInfo, task, opRes));
}

TEST(AscPrebuildUT, can_reuse_prebuild_cache_miss_support_info) {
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

TEST(AscPrebuildUT, can_reuse_prebuild_cache_running) {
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

TEST(AscPrebuildUT, can_reuse_prebuild_cache_completed_success) {
  TeCompileTaskCache::Instance().opPatternMap_.clear();
  auto opInfo = MakeOpInfo("completed");
  auto result = std::make_shared<OpBuildTaskResult>();
  result->statusCode = 0;
  result->result = "success";
  result->preCompileRetPtr = std::make_shared<PreCompileResult>("ElemWise");
  TeCompileTaskCache::Instance().opPatternMap_[opInfo] = std::make_pair(result, std::vector<OpBuildTaskPtr>());

  auto task = std::make_shared<OpBuildTask>();
  OpBuildTaskResultPtr opRes;
  EXPECT_TRUE(PreBuildManager::CanReusePreBuildCache(opInfo, task, opRes));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_SUCC);
  EXPECT_EQ(opRes, result);
  EXPECT_EQ(TeCompileTaskCache::Instance().GetOpPattern(opInfo), "ElemWise");
  TeCompileTaskCache::Instance().opPatternMap_.clear();
}

TEST(AscPrebuildUT, can_reuse_prebuild_cache_completed_failed) {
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

TEST(AscPrebuildUT, can_reuse_prebuild_disk_cache_no_node) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(PreBuildManager::CanReusePreBuildDiskCache(task));
}

TEST(AscPrebuildUT, can_reuse_prebuild_disk_cache_disabled) {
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

TEST(AscPrebuildUT, can_reuse_prebuild_disk_cache_hit) {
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

TEST(AscPrebuildUT, need_skip_prebuild_prebuild_pattern) {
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

TEST(AscPrebuildUT, need_skip_prebuild_ub_fusion_disabled) {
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

TEST(AscPrebuildUT, need_skip_prebuild_single_op_scene) {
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

TEST(AscPrebuildUT, need_skip_prebuild_default) {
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

TEST(AscPrebuildUT, need_skip_prebuild_disk_cache) {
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

TEST(AscPrebuildUT, can_reuse_prebuild_disk_cache_not_found) {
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

TEST(AscPrebuildUT, set_prebuild_targets_to_ctx) {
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
