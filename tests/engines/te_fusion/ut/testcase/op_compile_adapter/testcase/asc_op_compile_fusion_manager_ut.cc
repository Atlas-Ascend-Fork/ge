/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <queue>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <mockcpp/mockcpp.hpp>
#include <mockcpp/ChainingMockHelper.h>

#include "graph/compute_graph.h"
#include "graph/op_desc.h"
#include "graph/utils/attr_utils.h"
#include "common/tbe_op_info_cache.h"
#include "inc/te_fusion_error_code.h"
#include "inc/te_fusion_util_constants.h"
#include "python_adapter/python_adapter_manager.h"
#include "te_llt_utils.h"

#define protected public
#include "inc/te_fusion_types.h"
#include "graph/utils/graph_utils.h"
#undef protected

#define private public
#include "compile/opcompiler_fusion_manager.h"
#include "common/te_config_info.h"
#undef private
#undef public

namespace te {
namespace fusion {
namespace {

constexpr int kDelAllTasks = -1;

}  // namespace

TEST(AscFusionManagerUT, report_pending_task_info_empty) {
  TeFusionManager *manager = TeFusionManager::GetInstance();
  const auto saved = manager->dispatchedTask_;
  manager->dispatchedTask_.clear();
  manager->ReportPendingTaskInfo();
  manager->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, report_pending_task_info_with_null_task) {
  TeFusionManager *manager = TeFusionManager::GetInstance();
  const auto saved = manager->dispatchedTask_;
  manager->dispatchedTask_.clear();
  manager->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{1})] = nullptr;
  manager->ReportPendingTaskInfo();
  manager->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, report_pending_task_info_with_task) {
  TeFusionManager *manager = TeFusionManager::GetInstance();
  const auto saved = manager->dispatchedTask_;
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("pending_node", "Add");
  ge::Node node(opDesc, nullptr);

  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 2;
  task->opNodes.push_back(&node);

  manager->dispatchedTask_.clear();
  manager->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{2})] = task;
  manager->ReportPendingTaskInfo();
  manager->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, del_dispatched_task_empty) {
  std::vector<OpBuildTaskPtr> tasks;
  TeFusionManager::GetInstance()->DelDispatchedTask(tasks, kDelAllTasks);
  EXPECT_TRUE(tasks.empty());
}

TEST(AscFusionManagerUT, del_dispatched_task_all_with_null_tasks) {
  std::vector<OpBuildTaskPtr> tasks = {nullptr, nullptr};
  TeFusionManager::GetInstance()->DelDispatchedTask(tasks, kDelAllTasks);
  EXPECT_EQ(tasks.size(), 2U);
}

TEST(AscFusionManagerUT, del_dispatched_task_single_null) {
  std::vector<OpBuildTaskPtr> tasks = {nullptr};
  TeFusionManager::GetInstance()->DelDispatchedTask(tasks, 0);
  EXPECT_EQ(tasks.size(), 1U);
}

TEST(AscFusionManagerUT, del_dispatched_task_single_task) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 999;
  task->taskId = 999;
  std::vector<OpBuildTaskPtr> tasks = {task};

  TeFusionManager *manager = TeFusionManager::GetInstance();
  const auto saved = manager->dispatchedTask_;
  manager->dispatchedTask_.clear();
  manager->DelDispatchedTask(tasks, 0);
  EXPECT_TRUE(manager->dispatchedTask_.empty());
  manager->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, set_pre_build_result_null_task) {
  EXPECT_FALSE(TeFusionManager::SetPreBuildResult(nullptr, nullptr));
}

TEST(AscFusionManagerUT, set_pre_build_result_null_result) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(TeFusionManager::SetPreBuildResult(task, nullptr));
}

TEST(AscFusionManagerUT, set_pre_build_result_null_pre_compile_result) {
  auto task = std::make_shared<OpBuildTask>();
  auto result = std::make_shared<OpBuildTaskResult>();
  EXPECT_FALSE(TeFusionManager::SetPreBuildResult(task, result));
}

TEST(AscFusionManagerUT, compile_pending_task_empty) {
  std::vector<OpBuildTaskPtr> tasks;
  EXPECT_TRUE(TeFusionManager::GetInstance()->CompilePendingTask(tasks, nullptr, nullptr));
  EXPECT_TRUE(tasks.empty());
}

TEST(AscFusionManagerUT, compile_pending_task_with_null_task) {
  std::vector<OpBuildTaskPtr> tasks = {nullptr};
  EXPECT_TRUE(TeFusionManager::GetInstance()->CompilePendingTask(tasks, nullptr, nullptr));
  EXPECT_TRUE(tasks.empty());
}

TEST(AscFusionManagerUT, compile_pending_task_skip_finished_task) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 1;
  std::vector<OpBuildTaskPtr> tasks = {task};

  EXPECT_TRUE(TeFusionManager::GetInstance()->CompilePendingTask(tasks, task, nullptr));
  EXPECT_TRUE(tasks.empty());
}

TEST(AscFusionManagerUT, dump_fusion_op_info_to_json_file_no_debug_path) {
  auto task = std::make_shared<OpBuildTask>();
  task->jsonStr = "not-a-json";
  TeFusionManager::DumpFusionOpInfoToJsonFile(task);
}

TEST(AscFusionManagerUT, build_single_op_wrong_node_size) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(TeFusionManager::GetInstance()->BuildSingleOp(task));
}

TEST(AscFusionManagerUT, build_single_op_queues_duplicate_while_first_compile_is_pending) {
  InitPyHandleStub();
  auto &adapter = PythonAdapterManager::Instance();
  ASSERT_TRUE(adapter.Initialize());
  auto graph = std::make_shared<ge::ComputeGraph>("dispatch_graph");
  auto desc = std::make_shared<ge::OpDesc>("dispatch_relu", "Relu");
  ge::AttrUtils::SetStr(desc, kAicCntKeyOp, "2");
  ge::AttrUtils::SetStr(desc, kAivCntKeyOp, "4");
  ge::AttrUtils::SetListStr(desc, "variable_attr", {"threshold"});
  auto node = graph->AddNode(desc);
  ASSERT_NE(node, nullptr);
  auto info = std::make_shared<TbeOpInfo>(node->GetName(), "impl", "Relu", "AiCore");
  info->SetNode(node);
  TbeOpTensor input("x", {-1, 16}, "float16", "ND", ATTR_SHAPE_LIST);
  input.SetShapeRange({{1, 32}, {16, 16}});
  input.SetValidShape({2, 16});
  input.SetFirstLayer(true);
  input.SetIsInputConst(0);
  info->AddInput(TbeOpParam(TT_REQ, {input}));
  TbeOpTensor output("y", {-1, 16}, "float16", "ND", ATTR_SHAPE_LIST);
  output.SetValidShape({2, 16});
  info->AddOutput(TbeOpParam(TT_REQ, {output}));
  info->AddAttrValue(TbeAttrValue("mode", std::string("fast")));
  info->AddAttrValue(TbeAttrValue("threshold", 0.0f));
  TbeOpInfoCache::Instance().UpdateTbeOpInfo(node->GetName(), info);
  auto first = std::make_shared<OpBuildTask>();
  first->opNodes = {node.get()};
  first->kernel = "dispatch_relu_kernel";
  first->taskId = 1;
  auto second = std::make_shared<OpBuildTask>(*first);
  second->taskId = 2;

  TeFusionManager manager;
  const auto l1Size = PythonApiCall::Instance().GetL1SpaceSize();
  EXPECT_TRUE(manager.BuildSingleOp(first));
  EXPECT_EQ(first->status, OP_TASK_STATUS::OP_TASK_PENDING);
  EXPECT_EQ(first->pTbeOpInfo, info);
  EXPECT_EQ(info->GetKernelName(), first->kernel);
  EXPECT_TRUE(manager.BuildSingleOp(second));
  EXPECT_EQ(second->status, OP_TASK_STATUS::OP_TASK_PENDING);
  const std::vector<OpBuildTaskPtr> pending = {first, second};
  EXPECT_EQ(manager.opKernelMap_.at(first->kernel).second, pending);
  PythonApiCall::Instance().SetL1SpaceSize(l1Size);
  TbeOpInfoCache::Instance().FinalizeSessionInfo(node->GetName());
  EXPECT_TRUE(adapter.Finalize());
}

TEST(AscFusionManagerUT, reuse_completed_kernel_propagates_result_and_status) {
  TeFusionManager manager;
  auto prior = std::make_shared<OpBuildTaskResult>();
  const std::string kernel = "completed_relu";
  manager.opKernelMap_[kernel].first = prior;
  for (int status : {0, 1}) {
    prior->statusCode = status;
    auto task = std::make_shared<OpBuildTask>();
    OpBuildTaskResultPtr result;
    ASSERT_TRUE(manager.CanReuseTaskCache(kernel, manager.opKernelMap_, task, result));
    EXPECT_EQ(result, prior);
    EXPECT_EQ(task->opRes, prior);
    EXPECT_EQ(task->status, status == 0 ? OP_TASK_STATUS::OP_TASK_SUCC : OP_TASK_STATUS::OP_TASK_FAIL);
    EXPECT_TRUE(manager.opKernelMap_.at(kernel).second.empty());
  }
}

TEST(AscFusionManagerUT, prebuild_diagnostic_uses_original_node_identity) {
  auto graph = std::make_shared<ge::ComputeGraph>("diagnostic");
  auto node = graph->AddNode(std::make_shared<ge::OpDesc>("original_relu", "Relu"));
  ASSERT_NE(node, nullptr);
  TbeOpInfo info("renamed_relu", "impl", "Relu", "AiCore");
  info.SetNode(node);
  info.SetRealName(node->GetName());
  auto task = std::make_shared<OpBuildTask>();
  task->pPrebuildOp = &info;
  auto result = std::make_shared<OpBuildTaskResult>();
  result->type = 0;
  result->errArgs = "invalid input";
  std::string names;
  std::string types;
  std::string modules;
  TeFusionManager manager;
  manager.PrepareOpInfo(task, result, names, types, modules, TE_FUSION_LOG_ERROR);
  EXPECT_EQ(names, "original_relu");
  EXPECT_EQ(types, "Relu");
}

TEST(AscFusionManagerUT, build_fusion_op_empty_nodes) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(TeFusionManager::GetInstance()->BuildFusionOp(task, ""));
}

TEST(AscFusionManagerUT, compile_pending_task_success) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("out_node", "Add");

  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 10;
  task->taskId = 20;
  task->outNode = opDesc;
  task->kernel = "kernel_x";

  auto result = std::make_shared<OpBuildTaskResult>();
  result->statusCode = 0;
  result->compileRetType = CompileResultType::Cache;
  result->compileRetPtr = std::make_shared<CompileResult>();

  std::vector<OpBuildTaskPtr> tasks = {task};
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto savedList = mgr->finComTaskList;
  mgr->finComTaskList.clear();

  EXPECT_TRUE(mgr->CompilePendingTask(tasks, nullptr, result));
  EXPECT_EQ(mgr->finComTaskList.size(), 1U);
  EXPECT_TRUE(tasks.empty());

  mgr->finComTaskList = savedList;
}

TEST(AscFusionManagerUT, save_finished_task_success) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 100;
  task->taskId = 200;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->finishedTask_;
  mgr->finishedTask_.clear();
  EXPECT_TRUE(mgr->SaveFinishedTask(task));
  EXPECT_EQ(mgr->finishedTask_.count(100), 1U);
  EXPECT_EQ(mgr->finishedTask_[100].count(200), 1U);
  mgr->finishedTask_ = saved;
}

TEST(AscFusionManagerUT, save_finished_task_duplicate) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 100;
  task->taskId = 200;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->finishedTask_;
  mgr->finishedTask_.clear();
  EXPECT_TRUE(mgr->SaveFinishedTask(task));
  EXPECT_FALSE(mgr->SaveFinishedTask(task));
  mgr->finishedTask_ = saved;
}

TEST(AscFusionManagerUT, save_build_task_do_not_save) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 101;
  task->taskId = 201;
  task->status = OP_TASK_STATUS::OP_TASK_DO_NOT_SAVE_TASK;
  EXPECT_TRUE(TeFusionManager::GetInstance()->SaveBuildTask(task));
}

TEST(AscFusionManagerUT, save_build_task_success_status) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 102;
  task->taskId = 202;
  task->status = OP_TASK_STATUS::OP_TASK_SUCC;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->finishedTask_;
  mgr->finishedTask_.clear();
  EXPECT_TRUE(mgr->SaveBuildTask(task));
  EXPECT_EQ(mgr->finishedTask_.count(102), 1U);
  mgr->finishedTask_ = saved;
}

TEST(AscFusionManagerUT, save_build_task_pending_and_duplicate) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 103;
  task->taskId = 203;
  task->status = OP_TASK_STATUS::OP_TASK_PENDING;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->dispatchedTask_;
  mgr->dispatchedTask_.clear();
  EXPECT_TRUE(mgr->SaveBuildTask(task));
  EXPECT_EQ(mgr->dispatchedTask_.size(), 1U);
  EXPECT_TRUE(mgr->SaveBuildTask(task));
  EXPECT_EQ(mgr->dispatchedTask_.size(), 1U);
  mgr->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, set_compile_result_attr_null) {
  TeFusionManager::SetCompileResultAttr(nullptr, nullptr);
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  TeFusionManager::SetCompileResultAttr(opDesc, nullptr);
  SUCCEED();
}

TEST(AscFusionManagerUT, set_compile_result_attr_valid) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  auto result = std::make_shared<CompileResult>();
  result->jsonPath = "/tmp/op.json";
  result->binPath = "/tmp/op.o";
  result->jsonInfo = std::make_shared<nlohmann::json>();
  result->kernelBin = std::make_shared<ge::OpKernelBin>("k", std::vector<char>{'a'});
  TeFusionManager::SetCompileResultAttr(opDesc, result);
  SUCCEED();
}

TEST(AscFusionManagerUT, del_dispatched_task_by_key_not_found) {
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->dispatchedTask_;
  mgr->dispatchedTask_.clear();
  mgr->DelDispatchedTaskByKey(1, 2);
  EXPECT_TRUE(mgr->dispatchedTask_.empty());
  mgr->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, del_dispatched_task_by_key_found) {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 2;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->dispatchedTask_;
  mgr->dispatchedTask_.clear();
  mgr->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{2})] = task;
  mgr->DelDispatchedTaskByKey(1, 2);
  EXPECT_TRUE(mgr->dispatchedTask_.empty());
  mgr->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, find_lock_fp_handle_not_found) {
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->lockFpHandle_;
  mgr->lockFpHandle_.clear();
  EXPECT_EQ(mgr->FindLockFpHandle("no_such_kernel"), nullptr);
  mgr->lockFpHandle_ = saved;
}

TEST(AscFusionManagerUT, find_lock_fp_handle_found) {
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->lockFpHandle_;
  mgr->lockFpHandle_.clear();
  FILE *fp = tmpfile();
  mgr->lockFpHandle_["kernel_x"] = fp;
  EXPECT_EQ(mgr->FindLockFpHandle("kernel_x"), fp);
  fclose(fp);
  mgr->lockFpHandle_ = saved;
}

TEST(AscFusionManagerUT, save_lock_fp_handle_new_and_update) {
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->lockFpHandle_;
  mgr->lockFpHandle_.clear();
  FILE *fp1 = tmpfile();
  FILE *fp2 = tmpfile();
  mgr->SaveLockFpHandle("kernel_y", fp1);
  EXPECT_EQ(mgr->lockFpHandle_.size(), 1U);
  mgr->SaveLockFpHandle("kernel_y", fp2);
  EXPECT_EQ(mgr->lockFpHandle_["kernel_y"], fp2);
  fclose(fp1);
  fclose(fp2);
  mgr->lockFpHandle_ = saved;
}

TEST(AscFusionManagerUT, finalize_clears_all) {
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 2;
  mgr->finishedTask_[1][2] = task;
  mgr->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{2})] = task;
  mgr->finComTaskList.push_back(FinComTask{});
  mgr->opKernelMap_["k"] = {};
  mgr->fusionOpsKernel_["k"] = {};
  mgr->taskFusionMap_["k"] = {};
  mgr->Finalize();
  EXPECT_TRUE(mgr->finishedTask_.empty());
  EXPECT_TRUE(mgr->dispatchedTask_.empty());
  EXPECT_TRUE(mgr->finComTaskList.empty());
  EXPECT_TRUE(mgr->opKernelMap_.empty());
  EXPECT_TRUE(mgr->fusionOpsKernel_.empty());
  EXPECT_TRUE(mgr->taskFusionMap_.empty());
}

TEST(AscFusionManagerUT, is_opdebug_compile_empty) {
  EXPECT_FALSE(TeFusionManager::IsOpdebugCompile({}));
}

TEST(AscFusionManagerUT, is_opdebug_compile_null_info) {
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node1", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  EXPECT_FALSE(TeFusionManager::IsOpdebugCompile({node.get()}));
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
}

TEST(AscFusionManagerUT, is_opdebug_compile_with_debug_config) {
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node1", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  auto info = std::make_shared<TbeOpInfo>("node1", "", "Abs", "AIcoreEngine");
  info->SetOpDebugConfig("debug_cfg");
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("node1", info);
  EXPECT_TRUE(TeFusionManager::IsOpdebugCompile({node.get()}));
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
}

TEST(AscFusionManagerUT, can_reuse_build_disk_cache_empty_nodes) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(TeFusionManager::CanReuseBuildDiskCache(task));
}

TEST(AscFusionManagerUT, set_op_args_to_node_empty_nodes) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(TeFusionManager::SetOpArgsToNode(task));
}

TEST(AscFusionManagerUT, report_build_err_message_fusion_type) {
  auto task = std::make_shared<OpBuildTask>();
  auto result = std::make_shared<OpBuildTaskResult>();
  result->type = OP_TASK_TYPE_FUSION;
  TeFusionManager::ReportBuildErrMessage(task, "", result, "err");
  SUCCEED();
}

TEST(AscFusionManagerUT, report_build_err_message_null_task) {
  auto result = std::make_shared<OpBuildTaskResult>();
  result->type = 0;
  result->statusCode = 1;
  TeFusionManager::ReportBuildErrMessage(nullptr, "", result, "err");
  SUCCEED();
}

TEST(AscFusionManagerUT, find_build_task_list_prebuild) {
  auto task = std::make_shared<OpBuildTask>();
  task->kernel = "kernel_pre";
  task->pTbeOpInfo = std::make_shared<TbeOpInfo>("k", "", "Abs", "AIcoreEngine");
  TbeOpInfo prebuildOp("prebuild", "", "Abs", "AIcoreEngine");
  task->pPrebuildOp = &prebuildOp;
  EXPECT_EQ(TeFusionManager::GetInstance()->FindBuildTaskList(task), nullptr);
}

TEST(AscFusionManagerUT, find_build_task_list_single_op) {
  auto task = std::make_shared<OpBuildTask>();
  task->kernel = "kernel_single";
  task->pTbeOpInfo = std::make_shared<TbeOpInfo>("k", "", "Abs", "AIcoreEngine");
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->opKernelMap_;
  mgr->opKernelMap_.clear();
  mgr->opKernelMap_["kernel_single"] = {};
  EXPECT_NE(mgr->FindBuildTaskList(task), nullptr);
  mgr->opKernelMap_ = saved;
}

TEST(AscFusionManagerUT, find_build_task_list_super_kernel) {
  auto task = std::make_shared<OpBuildTask>();
  task->superKernelUniqueKey = "sk_key";
  TeFusionManager::GetInstance()->FindBuildTaskList(task);
  SUCCEED();
}

TEST(AscFusionManagerUT, find_build_task_list_fusion_op) {
  auto task = std::make_shared<OpBuildTask>();
  task->kernel = "kernel_fusion";
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->fusionOpsKernel_;
  mgr->fusionOpsKernel_.clear();
  mgr->fusionOpsKernel_["kernel_fusion"] = {};
  EXPECT_NE(mgr->FindBuildTaskList(task), nullptr);
  mgr->fusionOpsKernel_ = saved;
}

TEST(AscFusionManagerUT, find_build_task_list_task_fusion) {
  auto task = std::make_shared<OpBuildTask>();
  task->taskFusionUniqueKey = "tf_key";
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->taskFusionMap_;
  mgr->taskFusionMap_.clear();
  mgr->taskFusionMap_["tf_key"] = {};
  EXPECT_NE(mgr->FindBuildTaskList(task), nullptr);
  mgr->taskFusionMap_ = saved;
}

TEST(AscFusionManagerUT, find_build_task_list_default) {
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_EQ(TeFusionManager::GetInstance()->FindBuildTaskList(task), nullptr);
}

TEST(AscFusionManagerUT, finish_pending_task_no_match) {
  auto task = std::make_shared<OpBuildTask>();
  task->kernel = "no_such_kernel";
  task->pTbeOpInfo = std::make_shared<TbeOpInfo>("k", "", "Abs", "AIcoreEngine");
  auto result = std::make_shared<OpBuildTaskResult>();
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->opKernelMap_;
  mgr->opKernelMap_.clear();
  EXPECT_FALSE(mgr->FinishPendingTask(task, result));
  mgr->opKernelMap_ = saved;
}

TEST(AscFusionManagerUT, update_inhibition_info_for_log) {
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->taskStatisticsTime_;
  mgr->taskStatisticsTime_ = 0;
  EXPECT_TRUE(mgr->UpdateInhibitionInfoForLog());
  EXPECT_FALSE(mgr->UpdateInhibitionInfoForLog());
  mgr->taskStatisticsTime_ = saved;
}

TEST(AscFusionManagerUT, is_time_to_print_progress_hint) {
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->lastPrintTime_;
  std::time_t now = std::time(nullptr);
  mgr->lastPrintTime_ = 0;
  EXPECT_FALSE(mgr->IsTimeToPrintProgressHint());
  EXPECT_FALSE(mgr->IsTimeToPrintProgressHint());
  mgr->lastPrintTime_ = now - 20;
  EXPECT_TRUE(mgr->IsTimeToPrintProgressHint());
  mgr->lastPrintTime_ = saved;
}

TEST(AscFusionManagerUT, validate_and_get_rel_build_task_null) {
  std::pair<uint64_t, uint64_t> key;
  OpBuildTaskPtr task;
  EXPECT_FALSE(TeFusionManager::GetInstance()->ValidateAndGetRelBuildTask(nullptr, task, key));
}

TEST(AscFusionManagerUT, validate_and_get_rel_build_task_not_found) {
  auto result = std::make_shared<OpBuildTaskResult>();
  result->graphId = 1;
  result->taskId = 2;
  std::pair<uint64_t, uint64_t> key;
  OpBuildTaskPtr task;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->dispatchedTask_;
  mgr->dispatchedTask_.clear();
  EXPECT_FALSE(mgr->ValidateAndGetRelBuildTask(result, task, key));
  mgr->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, validate_and_get_rel_build_task_null_task) {
  auto result = std::make_shared<OpBuildTaskResult>();
  result->graphId = 1;
  result->taskId = 2;
  std::pair<uint64_t, uint64_t> key;
  OpBuildTaskPtr task;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->dispatchedTask_;
  mgr->dispatchedTask_.clear();
  mgr->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{2})] = nullptr;
  EXPECT_FALSE(mgr->ValidateAndGetRelBuildTask(result, task, key));
  mgr->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, validate_and_get_rel_build_task_success) {
  auto result = std::make_shared<OpBuildTaskResult>();
  result->graphId = 1;
  result->taskId = 2;
  auto buildTask = std::make_shared<OpBuildTask>();
  buildTask->graphId = 1;
  buildTask->taskId = 2;
  std::pair<uint64_t, uint64_t> key;
  OpBuildTaskPtr task;
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->dispatchedTask_;
  mgr->dispatchedTask_.clear();
  mgr->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{2})] = buildTask;
  EXPECT_TRUE(mgr->ValidateAndGetRelBuildTask(result, task, key));
  EXPECT_EQ(task, buildTask);
  EXPECT_TRUE(mgr->dispatchedTask_.empty());
  mgr->dispatchedTask_ = saved;
}

TEST(AscFusionManagerUT, prepare_pre_compile_info) {
  auto result = std::make_shared<OpBuildTaskResult>();
  result->preCompileRetPtr = std::make_shared<PreCompileResult>("pat");
  result->preCompileRetPtr->coreType = "core";
  result->preCompileRetPtr->prebuiltOptions = "opt";
  std::string pattern;
  std::string coreType;
  std::string options;
  TeFusionManager::GetInstance()->PreparePreCompileInfo(result, pattern, coreType, options);
  EXPECT_EQ(pattern, "pat");
  EXPECT_EQ(coreType, "core");
  EXPECT_EQ(options, "opt");

  result->preCompileRetPtr = nullptr;
  TeFusionManager::GetInstance()->PreparePreCompileInfo(result, pattern, coreType, options);
  EXPECT_TRUE(pattern.empty());
}

TEST(AscFusionManagerUT, get_op_module_name_no_op_info) {
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  auto task = std::make_shared<OpBuildTask>();
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node_mod", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  std::string moduleNames;
  TeFusionManager::GetOpModuleName(task, moduleNames);
  EXPECT_TRUE(moduleNames.empty());
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
}

TEST(AscFusionManagerUT, get_op_module_name_with_op_info) {
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  auto task = std::make_shared<OpBuildTask>();
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node_mod", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  auto info = std::make_shared<TbeOpInfo>("node_mod", "module_a", "Abs", "AIcoreEngine");
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("node_mod", info);
  std::string moduleNames;
  TeFusionManager::GetOpModuleName(task, moduleNames);
  EXPECT_FALSE(moduleNames.empty());
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
}

TEST(AscFusionManagerUT, get_op_module_name_prebuild) {
  auto task = std::make_shared<OpBuildTask>();
  TbeOpInfo prebuildOp("prebuild", "module_b", "Abs", "AIcoreEngine");
  task->pPrebuildOp = &prebuildOp;
  std::string moduleNames;
  TeFusionManager::GetOpModuleName(task, moduleNames);
  SUCCEED();
}

TEST(AscFusionManagerUT, add_to_finished_task_list) {
  auto task = std::make_shared<OpBuildTask>();
  task->outNode = std::make_shared<ge::OpDesc>("out", "Abs");
  auto result = std::make_shared<OpBuildTaskResult>();
  result->graphId = 1;
  result->taskId = 2;
  result->statusCode = 0;
  result->infoMsg = "info";
  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto saved = mgr->finComTaskList;
  mgr->finComTaskList.clear();
  FinComTask item;
  mgr->AddToFinishedTaskList(task, result, item);
  EXPECT_EQ(item.graphId, 1U);
  EXPECT_EQ(item.taskId, 2U);
  EXPECT_EQ(mgr->finComTaskList.size(), 1U);
  mgr->finComTaskList = saved;
}

TEST(AscFusionManagerUT, log_task_completion) {
  auto task = std::make_shared<OpBuildTask>();
  task->start_time = std::time(nullptr);
  FinComTask item;
  item.graphId = 1;
  item.taskId = 2;
  item.status = 0;
  TeFusionManager::GetInstance()->LogTaskCompletion(item, task, "op1", "Abs");
  SUCCEED();
}

TEST(AscFusionManagerUT, set_build_results_single) {
  auto task = std::make_shared<OpBuildTask>();
  task->outNode = std::make_shared<ge::OpDesc>("out", "Abs");
  auto result = std::make_shared<OpBuildTaskResult>();
  EXPECT_TRUE(TeFusionManager::GetInstance()->SetBuildResults(task, result));
}

TEST(AscFusionManagerUT, report_build_err_message_with_nodes) {
  auto task = std::make_shared<OpBuildTask>();
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  auto result = std::make_shared<OpBuildTaskResult>();
  result->type = 0;
  result->statusCode = 1;
  result->taskId = 5;
  TeFusionManager::ReportBuildErrMessage(task, "module", result, "some compile error");
  SUCCEED();
}

TEST(AscFusionManagerUT, report_build_err_message_with_prebuild) {
  auto task = std::make_shared<OpBuildTask>();
  TbeOpInfo prebuildOp("prebuild", "", "Abs", "AIcoreEngine");
  task->pPrebuildOp = &prebuildOp;
  auto result = std::make_shared<OpBuildTaskResult>();
  result->type = 0;
  result->statusCode = 1;
  result->taskId = 5;
  TeFusionManager::ReportBuildErrMessage(task, "module", result, "some compile error");
  SUCCEED();
}

TEST(AscFusionManagerUT, report_build_err_message_died_process) {
  auto task = std::make_shared<OpBuildTask>();
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  auto result = std::make_shared<OpBuildTaskResult>();
  result->type = 0;
  result->statusCode = ERROR_DIED_PROCESS_STATUS_CODE;
  result->taskId = 5;
  TeFusionManager::ReportBuildErrMessage(task, "module", result, "some compile error");
  SUCCEED();
}

bool GetFinishedCompilationTaskStub(te::fusion::PythonAdapterManager *, const uint64_t graphId,
                                    std::vector<OpBuildTaskResultPtr> &taskRetVec) {
  auto result = std::make_shared<OpBuildTaskResult>();
  result->graphId = graphId;
  result->taskId = 1;
  result->type = 0;
  result->statusCode = 1;
  result->result = "compile_fail";
  result->errArgs = "input: ({a}{b})outputs: ({c})attrs: ({d})";
  result->pyExceptMsg = "err prefix File \"/path/a.cc\" File \"/path/b.cc\" runtime error tail";
  taskRetVec.push_back(result);
  return true;
}

TEST(AscFusionManagerUT, get_finished_compilation_task_full) {
  MOCKER_CPP(&te::fusion::PythonAdapterManager::GetFinishedCompilationTask,
             bool (te::fusion::PythonAdapterManager::*)(const uint64_t, std::vector<OpBuildTaskResultPtr> &) const)
      .stubs()
      .will(invoke(GetFinishedCompilationTaskStub));

  TeFusionManager *mgr = TeFusionManager::GetInstance();
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 1;
  task->outNode = std::make_shared<ge::OpDesc>("out", "Abs");
  task->start_time = std::time(nullptr);
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  task->opNodes.push_back(nullptr);

  const auto savedDispatch = mgr->dispatchedTask_;
  const auto savedFinList = mgr->finComTaskList;
  mgr->dispatchedTask_.clear();
  mgr->finComTaskList.clear();
  mgr->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{1})] = task;

  EXPECT_FALSE(mgr->GetFinishedCompilationTask(1));

  mgr->dispatchedTask_ = savedDispatch;
  mgr->finComTaskList = savedFinList;
  GlobalMockObject::reset();
}

bool GetFinishedCompilationTaskStubTypeSingle(te::fusion::PythonAdapterManager *, const uint64_t graphId,
                                              std::vector<OpBuildTaskResultPtr> &taskRetVec) {
  auto result = std::make_shared<OpBuildTaskResult>();
  result->graphId = graphId;
  result->taskId = 1;
  result->type = 1;
  result->statusCode = 1;
  result->result = "compile_fail";
  result->errArgs = "input: ({a})";
  std::string longPyExceptMsg = "File \"/a.cc\" ";
  longPyExceptMsg.append(900, 'x');
  result->pyExceptMsg = longPyExceptMsg;
  taskRetVec.push_back(result);
  return true;
}

TEST(AscFusionManagerUT, get_finished_compilation_task_type_single) {
  MOCKER_CPP(&te::fusion::PythonAdapterManager::GetFinishedCompilationTask,
             bool (te::fusion::PythonAdapterManager::*)(const uint64_t, std::vector<OpBuildTaskResultPtr> &) const)
      .stubs()
      .will(invoke(GetFinishedCompilationTaskStubTypeSingle));

  TeFusionManager *mgr = TeFusionManager::GetInstance();
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 1;
  task->outNode = std::make_shared<ge::OpDesc>("out", "Abs");
  task->start_time = std::time(nullptr);
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());

  const auto savedDispatch = mgr->dispatchedTask_;
  const auto savedFinList = mgr->finComTaskList;
  mgr->dispatchedTask_.clear();
  mgr->finComTaskList.clear();
  mgr->dispatchedTask_[std::make_pair(uint64_t{1}, uint64_t{1})] = task;

  EXPECT_FALSE(mgr->GetFinishedCompilationTask(1));

  mgr->dispatchedTask_ = savedDispatch;
  mgr->finComTaskList = savedFinList;
  GlobalMockObject::reset();
}

TEST(AscFusionManagerUT, dump_fusion_op_info_parse_fail) {
  TeConfigInfo &cfg = TeConfigInfo::Instance();
  const size_t envIndex = static_cast<size_t>(TeConfigInfo::EnvItem::ParaDebugPath);
  const std::string savedEnv = cfg.env_item_vec_[envIndex];
  cfg.env_item_vec_[envIndex] = "/tmp/para_debug";
  auto task = std::make_shared<OpBuildTask>();
  task->jsonStr = "not-json";
  TeFusionManager::DumpFusionOpInfoToJsonFile(task);
  cfg.env_item_vec_[envIndex] = savedEnv;
  SUCCEED();
}

TEST(AscFusionManagerUT, dump_fusion_op_info_full) {
  TeConfigInfo &cfg = TeConfigInfo::Instance();
  const size_t envIndex = static_cast<size_t>(TeConfigInfo::EnvItem::ParaDebugPath);
  const std::string savedEnv = cfg.env_item_vec_[envIndex];
  cfg.env_item_vec_[envIndex] = "/tmp/para_debug";
  auto task = std::make_shared<OpBuildTask>();
  task->jsonStr = "{}";
  task->graphId = 1;
  task->taskId = 2;
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  TeFusionManager::DumpFusionOpInfoToJsonFile(task);
  cfg.env_item_vec_[envIndex] = savedEnv;
  SUCCEED();
}

bool GenerateStrSha256HashValueFailStub(te::fusion::PythonApiCall *, const std::string &, std::string &) {
  return false;
}

bool GenerateStrSha256HashValueSuccStub(te::fusion::PythonApiCall *, const std::string &, std::string &result) {
  result = "sha256_hash";
  return true;
}

TEST(AscFusionManagerUT, update_op_task_for_compile_cache_compile_info_fail) {
  MOCKER_CPP(&te::fusion::PythonApiCall::GenerateStrSha256HashValue,
             bool (te::fusion::PythonApiCall::*)(const std::string &, std::string &) const)
      .stubs()
      .will(invoke(GenerateStrSha256HashValueFailStub));
  auto task = std::make_shared<OpBuildTask>();
  auto compileResult = std::make_shared<CompileResult>();
  compileResult->jsonInfo = std::make_shared<nlohmann::json>();
  (*compileResult->jsonInfo)["compileInfo"] = nlohmann::json::object();
  compileResult->jsonPath = "/tmp/op.json";
  EXPECT_FALSE(TeFusionManager::UpdateOpTaskForCompileCache(task, compileResult));
  GlobalMockObject::reset();
}

TEST(AscFusionManagerUT, update_op_task_for_compile_cache_compile_info_succ) {
  MOCKER_CPP(&te::fusion::PythonApiCall::GenerateStrSha256HashValue,
             bool (te::fusion::PythonApiCall::*)(const std::string &, std::string &) const)
      .stubs()
      .will(invoke(GenerateStrSha256HashValueSuccStub));
  auto task = std::make_shared<OpBuildTask>();
  auto compileResult = std::make_shared<CompileResult>();
  compileResult->jsonInfo = std::make_shared<nlohmann::json>();
  (*compileResult->jsonInfo)["compileInfo"] = nlohmann::json::object();
  compileResult->jsonPath = "/tmp/op.json";
  EXPECT_TRUE(TeFusionManager::UpdateOpTaskForCompileCache(task, compileResult));
  EXPECT_EQ(task->opRes->compile_info_key, "sha256_hash");
  GlobalMockObject::reset();
}

TEST(AscFusionManagerUT, set_pre_build_result_extra_params_valid_json) {
  TbeOpInfoPtr pTbeOpInfo = std::make_shared<TbeOpInfo>("op", "", "Abs", "AIcoreEngine");
  pTbeOpInfo->SetExtraParams("{}");
  TbeOpInfo prebuildOp("prebuild", "", "Abs", "AIcoreEngine");
  auto task = std::make_shared<OpBuildTask>();
  task->kernel = "kernel_x";
  task->pPrebuildOp = &prebuildOp;
  task->pTbeOpInfo = pTbeOpInfo;
  auto result = std::make_shared<OpBuildTaskResult>();
  result->preCompileRetPtr = std::make_shared<PreCompileResult>("pat");
  result->preCompileRetPtr->prebuiltOptions = "opt";
  result->preCompileRetType = PreCompileResultType::Config;
  EXPECT_TRUE(TeFusionManager::SetPreBuildResult(task, result));
}

TEST(AscFusionManagerUT, set_build_results_prebuild) {
  auto task = std::make_shared<OpBuildTask>();
  TbeOpInfo prebuildOp("prebuild", "", "Abs", "AIcoreEngine");
  task->pPrebuildOp = &prebuildOp;
  task->pTbeOpInfo = std::make_shared<TbeOpInfo>("op", "", "Abs", "AIcoreEngine");
  auto result = std::make_shared<OpBuildTaskResult>();
  result->preCompileRetPtr = std::make_shared<PreCompileResult>("pat");
  result->preCompileRetPtr->coreType = "VectorCore";
  result->preCompileRetType = PreCompileResultType::Config;
  EXPECT_TRUE(TeFusionManager::GetInstance()->SetBuildResults(task, result));
}

TEST(AscFusionManagerUT, set_pre_build_result_full) {
  TbeOpInfoPtr pTbeOpInfo = std::make_shared<TbeOpInfo>("op", "", "Abs", "AIcoreEngine");
  TbeOpInfo prebuildOp("prebuild", "", "Abs", "AIcoreEngine");
  prebuildOp.SetPrebuildPattern("CustomPattern");
  auto task = std::make_shared<OpBuildTask>();
  task->kernel = "kernel_x";
  task->pPrebuildOp = &prebuildOp;
  task->pTbeOpInfo = pTbeOpInfo;
  auto result = std::make_shared<OpBuildTaskResult>();
  result->preCompileRetPtr = std::make_shared<PreCompileResult>("pattern_online");
  result->preCompileRetPtr->coreType = "VectorCore";
  result->preCompileRetPtr->prebuiltOptions = "opt";
  result->preCompileRetType = PreCompileResultType::Online;
  EXPECT_TRUE(TeFusionManager::SetPreBuildResult(task, result));
  EXPECT_EQ(result->preCompileRetPtr->opPattern, "CustomPattern");
  EXPECT_EQ(pTbeOpInfo->GetOpCoreType(), "VectorCore");
}

TEST(AscFusionManagerUT, set_pre_build_result_invalid_extra_params) {
  TbeOpInfoPtr pTbeOpInfo = std::make_shared<TbeOpInfo>("op", "", "Abs", "AIcoreEngine");
  pTbeOpInfo->SetExtraParams("not-json");
  TbeOpInfo prebuildOp("prebuild", "", "Abs", "AIcoreEngine");
  auto task = std::make_shared<OpBuildTask>();
  task->kernel = "kernel_x";
  task->pPrebuildOp = &prebuildOp;
  task->pTbeOpInfo = pTbeOpInfo;
  auto result = std::make_shared<OpBuildTaskResult>();
  result->preCompileRetPtr = std::make_shared<PreCompileResult>("pat");
  result->preCompileRetPtr->prebuiltOptions = "opt";
  result->preCompileRetType = PreCompileResultType::Config;
  EXPECT_FALSE(TeFusionManager::SetPreBuildResult(task, result));
}

TEST(AscFusionManagerUT, update_op_task_for_compile_cache) {
  auto task = std::make_shared<OpBuildTask>();
  auto compileResult = std::make_shared<CompileResult>();
  compileResult->jsonInfo = std::make_shared<nlohmann::json>();
  compileResult->jsonPath = "/tmp/op.json";
  EXPECT_TRUE(TeFusionManager::UpdateOpTaskForCompileCache(task, compileResult));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_SUCC);
  EXPECT_NE(task->opRes, nullptr);
  EXPECT_EQ(task->opRes->compileRetType, CompileResultType::Cache);
}

TEST(AscFusionManagerUT, set_op_args_to_node_invalid_json) {
  auto task = std::make_shared<OpBuildTask>();
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  task->jsonStr = "not-json";
  EXPECT_FALSE(TeFusionManager::SetOpArgsToNode(task));
}

TEST(AscFusionManagerUT, update_preops_no_op_info) {
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  auto task = std::make_shared<OpBuildTask>();
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("g");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node_up", "Abs");
  ge::NodePtr node = graph->AddNode(opDesc);
  task->opNodes.push_back(node.get());
  TeFusionManager::UpdatePreops(task);
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  SUCCEED();
}

TEST(AscFusionManagerUT, check_pre_build_op) {
  bool isPreBuild = false;
  EXPECT_FALSE(TeFusionManager::CheckPreBuildOp("", isPreBuild));
  EXPECT_TRUE(TeFusionManager::CheckPreBuildOp("no_such_op", isPreBuild));
  EXPECT_FALSE(isPreBuild);
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
  auto info = std::make_shared<TbeOpInfo>("reg_op", "", "Abs", "AIcoreEngine");
  TbeOpInfoCache::Instance().UpdateTbeOpInfo("reg_op", info);
  EXPECT_TRUE(TeFusionManager::CheckPreBuildOp("reg_op", isPreBuild));
  EXPECT_TRUE(isPreBuild);
  TbeOpInfoCache::Instance().FinalizeSessionInfo("");
}

}  // namespace fusion
}  // namespace te
