/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <gtest/gtest.h>
#include <mockcpp/ChainingMockHelper.h>
#include <mockcpp/mockcpp.hpp>

#define protected public
#include "inc/te_fusion_util_constants.h"
#include "te_llt_utils.h"
#include "te_fusion_base.h"
#undef protected

#define private public
#include "compile/opcompiler_fusion_manager.h"
#undef private
#undef public

#include "compile/superkernel_task.h"

namespace te {
namespace fusion {
namespace {
OpBuildTaskPtr MakeSkTask(const std::string &kernel = "") {
  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 1;
  task->taskId = 2;
  task->kernel = kernel;
  return task;
}

bool GenerateStrSha256HashValueStub(PythonApiCall *This, const std::string &str, std::string &res) {
  res = "testSuccess";
  return true;
}
}  // namespace

TEST(AscSuperKernelUT, normalize_event_id_maps_duplicates) {
  SuperKernelTaskManager &manager = SuperKernelTaskManager::GetInstance();
  std::unordered_map<int64_t, int64_t> mapping;
  int64_t eventCnt = 0;

  EXPECT_EQ(manager.NormalizeEventId(10, eventCnt, mapping), 0);
  EXPECT_EQ(manager.NormalizeEventId(20, eventCnt, mapping), 1);
  EXPECT_EQ(manager.NormalizeEventId(10, eventCnt, mapping), 0);
  EXPECT_EQ(eventCnt, 2);
}

TEST(AscSuperKernelUT, get_cv_cnt_from_node) {
  SuperKernelTaskManager &manager = SuperKernelTaskManager::GetInstance();
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("sk_node", "Add");
  (void)ge::AttrUtils::SetStr(opDesc, "_op_aicore_num", "4");
  (void)ge::AttrUtils::SetStr(opDesc, "_op_vectorcore_num", "2");
  ge::Node node(opDesc, nullptr);

  int64_t maxAicCnt = 0;
  int64_t maxVecCnt = 0;
  manager.GetCVCntFromNode(&node, maxAicCnt, maxVecCnt);
  EXPECT_EQ(maxAicCnt, 4);
  EXPECT_EQ(maxVecCnt, 2);
}

TEST(AscSuperKernelUT, can_reuse_cache_miss) {
  SuperKernelTaskMap spkMap;
  auto task = MakeSkTask("kernel_x");
  EXPECT_FALSE(SuperKernelTaskManager::CanReuseCache("not_exist", spkMap, task));
}

TEST(AscSuperKernelUT, can_reuse_cache_hit_with_result) {
  SuperKernelTaskMap spkMap;
  auto result = std::make_shared<OpBuildTaskResult>();
  result->statusCode = 0;
  spkMap["kernel_hit"] = std::make_pair(result, std::vector<OpBuildTaskPtr>());

  auto task = MakeSkTask("kernel_hit");
  EXPECT_TRUE(SuperKernelTaskManager::CanReuseCache("kernel_hit", spkMap, task));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_SUCC);
  EXPECT_EQ(task->opRes, result);
}

TEST(AscSuperKernelUT, can_reuse_cache_hit_with_failed_result) {
  SuperKernelTaskMap spkMap;
  auto result = std::make_shared<OpBuildTaskResult>();
  result->statusCode = 1;
  spkMap["kernel_fail"] = std::make_pair(result, std::vector<OpBuildTaskPtr>());

  auto task = MakeSkTask("kernel_fail");
  EXPECT_TRUE(SuperKernelTaskManager::CanReuseCache("kernel_fail", spkMap, task));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_FAIL);
}

TEST(AscSuperKernelUT, can_reuse_cache_pending_task) {
  SuperKernelTaskMap spkMap;
  auto pending = MakeSkTask("pending_kernel");
  spkMap["kernel_pending"] = std::make_pair(nullptr, std::vector<OpBuildTaskPtr>({pending}));

  auto task = MakeSkTask();
  EXPECT_TRUE(SuperKernelTaskManager::CanReuseCache("kernel_pending", spkMap, task));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_PENDING);
  EXPECT_EQ(task->kernel, "pending_kernel");
  EXPECT_EQ(spkMap["kernel_pending"].second.size(), 2U);
}

TEST(AscSuperKernelUT, get_pending_task) {
  SuperKernelTaskManager &manager = SuperKernelTaskManager::GetInstance();
  manager.Finalize();
  auto task = MakeSkTask();
  manager.superKernelMap_["unique_1"] = std::make_pair(nullptr, std::vector<OpBuildTaskPtr>({task}));

  std::pair<OpBuildTaskResultPtr, std::vector<OpBuildTaskPtr>> *pMatch = nullptr;
  manager.GetPendingTask("unique_1", pMatch);
  EXPECT_NE(pMatch, nullptr);
  EXPECT_EQ(pMatch->second.size(), 1U);

  pMatch = nullptr;
  manager.GetPendingTask("not_exist", pMatch);
  EXPECT_EQ(pMatch, nullptr);
  manager.Finalize();
}

TEST(AscSuperKernelUT, can_reuse_cache_empty_pending_queue) {
  SuperKernelTaskMap spkMap;
  spkMap["empty_pending"] = std::make_pair(nullptr, std::vector<OpBuildTaskPtr>());
  auto task = MakeSkTask("empty_pending");
  EXPECT_FALSE(SuperKernelTaskManager::CanReuseCache("empty_pending", spkMap, task));
}

TEST(AscSuperKernelUT, super_kernel_task_missing_json_path) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("spk_fail_graph");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("spk_fail_node", "Add");
  ge::NodePtr node = graph->AddNode(opDesc);
  (void)ge::AttrUtils::SetBool(opDesc, "_hccl", true);

  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 3;
  task->taskId = 4;
  task->opNodes.push_back(node.get());

  EXPECT_FALSE(SuperKernelTaskManager::GetInstance().SuperKernelTask(task));
}

TEST(AscSuperKernelUT, build_super_kernel_failed_task) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("spk_build_fail_graph");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("spk_build_fail_node", "Add");
  ge::NodePtr node = graph->AddNode(opDesc);
  (void)ge::AttrUtils::SetBool(opDesc, "_hccl", true);

  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 5;
  task->taskId = 6;
  task->opNodes.push_back(node.get());

  TeFusionManager *mgr = TeFusionManager::GetInstance();
  const auto savedFinished = mgr->finishedTask_;
  const auto savedDispatched = mgr->dispatchedTask_;
  mgr->finishedTask_.clear();
  mgr->dispatchedTask_.clear();

  EXPECT_EQ(SuperKernelTaskManager::GetInstance().BuildSuperKernel(task), OP_BUILD_SUCC);
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_FAIL);

  mgr->finishedTask_ = savedFinished;
  mgr->dispatchedTask_ = savedDispatched;
}

TEST(AscSuperKernelUT, super_kernel_task_full_path) {
  ge::ComputeGraphPtr graph = std::make_shared<ge::ComputeGraph>("spk_full_graph");
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("spk_full_node", "Add");
  ge::NodePtr node = graph->AddNode(opDesc);
  (void)ge::AttrUtils::SetBool(opDesc, "_hccl", true);
  (void)ge::AttrUtils::SetStr(opDesc, SPK_KERNELNAME, "sub_kernel__kernel_0");
  (void)ge::AttrUtils::SetStr(opDesc, "json_file_path", "/tmp/fake.json");
  (void)ge::AttrUtils::SetStr(opDesc, "bin_file_path", "/tmp/fake.o");
  (void)ge::AttrUtils::SetListInt(opDesc, "_sk_rcv_event_ids", std::vector<int64_t>{10, 10});
  (void)ge::AttrUtils::SetListInt(opDesc, "_sk_send_event_ids", std::vector<int64_t>{10, 20});
  (void)ge::AttrUtils::SetStr(opDesc, "SPK_task_type", "custom");
  (void)ge::AttrUtils::SetStr(opDesc, SPK_OPTIONS, "opt=1");

  auto task = std::make_shared<OpBuildTask>();
  task->graphId = 7;
  task->taskId = 8;
  task->opNodes.push_back(node.get());

  MOCKER_CPP(&PythonApiCall::GenerateStrSha256HashValue,
             bool (PythonApiCall::*)(const std::string &, std::string &) const)
      .stubs()
      .will(invoke(GenerateStrSha256HashValueStub));

  SuperKernelTaskManager &manager = SuperKernelTaskManager::GetInstance();
  manager.Finalize();
  (void)manager.SuperKernelTask(task);
  EXPECT_EQ(task->kernel, "te_superkernel_testSuccess");
  manager.Finalize();
  GlobalMockObject::verify();
}
}  // namespace fusion
}  // namespace te
