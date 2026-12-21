/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "user_graphs_manager.h"
#include "common/checker.h"
#include "graph/utils/graph_utils_ex.h"
#include "common/memory/tensor_trans_utils.h"
#include "api/aclgrph/option_utils.h"

namespace ge {
uint32_t UserGraphsManager::AllocInnerGraphId() {
  return graph_manager_.AllocGraphId();
}

void UserGraphsManager::RegisterInnerGraphOwner(uint32_t inner_graph_id, uint32_t user_graph_id) {
  const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  inner_to_user_graph_id_[inner_graph_id] = user_graph_id;
}

void UserGraphsManager::UnregisterInnerGraphOwner(uint32_t inner_graph_id) {
  const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  (void)inner_to_user_graph_id_.erase(inner_graph_id);
}

Status UserGraphsManager::GetInnerGraphId(uint32_t user_graph_id, uint32_t &inner_graph_id) const {
  const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  const auto iter = user_to_inner_graph_id_.find(user_graph_id);
  GE_CHK_BOOL_RET_STATUS_NOLOG(iter != user_to_inner_graph_id_.end(), GE_GRAPH_GRAPH_NOT_EXIST);
  inner_graph_id = iter->second;
  return SUCCESS;
}

uint32_t UserGraphsManager::ResolveUserGraphId(uint32_t inner_graph_id) const {
  const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  const auto iter = inner_to_user_graph_id_.find(inner_graph_id);
  return iter != inner_to_user_graph_id_.end() ? iter->second : inner_graph_id;
}

GraphManager &UserGraphsManager::GetGraphManager() {
  return graph_manager_;
}

bool UserGraphsManager::TryResolveDirectGraph(uint32_t user_graph_id, uint32_t &inner_graph_id) const {
  const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  const auto iter = user_to_inner_graph_id_.find(user_graph_id);
  if (iter != user_to_inner_graph_id_.end()) {
    inner_graph_id = iter->second;
    return true;
  }
  if (ids_to_user_graph_ctrl_.find(user_graph_id) != ids_to_user_graph_ctrl_.end()) {
    return false;
  }
  const uint32_t fallback_id = (inner_to_user_graph_id_.count(user_graph_id) > 0U) ? INVALID_GRAPH_ID : user_graph_id;
  if (!EnableAutoFuse() || (fallback_id != INVALID_GRAPH_ID && graph_manager_.HasGraphNode(fallback_id))) {
    inner_graph_id = fallback_id;
    return true;
  }
  return false;
}

Status UserGraphsManager::IsExecuteGraph(uint32_t user_graph_id, bool &is_execute_graph) const {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (!TryResolveDirectGraph(user_graph_id, inner_graph_id) || inner_graph_id == INVALID_GRAPH_ID ||
      !graph_manager_.HasGraphNode(inner_graph_id)) {
    is_execute_graph = false;
    return SUCCESS;
  }

  GraphNodePtr graph_node;
  const Status ret = graph_manager_.GetGraphNode(inner_graph_id, graph_node);
  if (ret == SUCCESS) {
    GE_ASSERT_NOTNULL(graph_node);
    const auto graph = graph_node->GetGraph();
    GE_ASSERT_NOTNULL(graph);
    is_execute_graph = GraphUtilsEx::IsExecuteGraph(*graph);
    return SUCCESS;
  }
  return ret;
}

bool UserGraphsManager::IsGraphIdRegistered(uint32_t graph_id) const {
  {
    const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    if (ids_to_user_graph_ctrl_.find(graph_id) != ids_to_user_graph_ctrl_.end() ||
        user_to_inner_graph_id_.find(graph_id) != user_to_inner_graph_id_.end()) {
      return true;
    }
    if (inner_to_user_graph_id_.count(graph_id) > 0U) {
      return false;
    }
  }
  return graph_manager_.HasGraphNode(graph_id);
}

Status UserGraphsManager::AddGraph(uint32_t user_graph_id, const Graph &graph,
                                   const std::map<std::string, std::string> &options) {
  const bool is_execute_graph = GraphUtilsEx::IsExecuteGraph(graph);
  if (is_execute_graph || !EnableAutoFuse()) {
    uint32_t existing_inner_id = INVALID_GRAPH_ID;
    {
      const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
      GE_CHK_BOOL_RET_STATUS(ids_to_user_graph_ctrl_.find(user_graph_id) == ids_to_user_graph_ctrl_.end(),
                             GE_GRAPH_GRAPH_ALREADY_EXIST, "Graph id:%u already exists.", user_graph_id);
      const auto iter = user_to_inner_graph_id_.find(user_graph_id);
      if (iter != user_to_inner_graph_id_.end()) {
        existing_inner_id = iter->second;
      }
    }
    if (existing_inner_id != INVALID_GRAPH_ID) {
      return graph_manager_.AddGraph(existing_inner_id, graph, options, domi::GetContext());
    }
    const uint32_t inner_graph_id = graph_manager_.ReserveOrAllocGraphId(user_graph_id);
    const Status ret = graph_manager_.AddGraph(inner_graph_id, graph, options, domi::GetContext());
    if (ret != SUCCESS) {
      graph_manager_.ReleaseGraphId(inner_graph_id);
      return ret;
    }
    const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    user_to_inner_graph_id_[user_graph_id] = inner_graph_id;
    if (inner_graph_id != user_graph_id) {
      inner_to_user_graph_id_[inner_graph_id] = user_graph_id;
    }
    return SUCCESS;
  }
  auto compute_graph = GraphUtilsEx::GetComputeGraph(graph);
  GE_ASSERT_NOTNULL(compute_graph);
  SetLocalOmgContext(domi::GetContext());
  GetThreadLocalContext().SetGraphOption(options);
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  GE_CHK_BOOL_RET_STATUS(user_to_inner_graph_id_.find(user_graph_id) == user_to_inner_graph_id_.end(),
                         GE_GRAPH_GRAPH_ALREADY_EXIST, "Graph id:%u already exists.", user_graph_id);
  auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  if (iter == ids_to_user_graph_ctrl_.end()) {
    auto user_graph_ctrl =
        MakeUnique<UserGraphControl>(user_graph_id, compute_graph, compile_context_, graph_manager_, options);
    GE_ASSERT_NOTNULL(user_graph_ctrl);
    GE_ASSERT_SUCCESS(user_graph_ctrl->AddGraphInstance());
    ids_to_user_graph_ctrl_[user_graph_id] = std::move(user_graph_ctrl);
  } else {
    GE_ASSERT_SUCCESS(iter->second->AddGraphInstance());
  }
  return SUCCESS;
}

Status UserGraphsManager::AddGraphWithCopy(uint32_t user_graph_id, const Graph &graph,
                                           const std::map<std::string, std::string> &options) {
  GE_CHK_BOOL_RET_STATUS(!IsGraphIdRegistered(user_graph_id), GE_GRAPH_GRAPH_ALREADY_EXIST,
                         "Graph already exists, graph_id:%u.", user_graph_id);
  if (!GraphUtilsEx::IsExecuteGraph(graph) && EnableAutoFuse()) {
    AscendString name;
    GE_ASSERT_GRAPH_SUCCESS(graph.GetName(name));
    Graph copy(name.GetString());
    GE_ASSERT_GRAPH_SUCCESS(copy.CopyFrom(graph));
    return AddGraph(user_graph_id, copy, options);
  }
  const uint32_t inner_graph_id = graph_manager_.ReserveOrAllocGraphId(user_graph_id);
  const Status ret = graph_manager_.AddGraphWithCopy(inner_graph_id, graph, options, domi::GetContext());
  if (ret != SUCCESS) {
    graph_manager_.ReleaseGraphId(inner_graph_id);
    return ret;
  }
  const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  user_to_inner_graph_id_[user_graph_id] = inner_graph_id;
  if (inner_graph_id != user_graph_id) {
    inner_to_user_graph_id_[inner_graph_id] = user_graph_id;
  }
  return SUCCESS;
}

Status UserGraphsManager::ForkGraph(uint32_t origin_user_graph_id, uint32_t forked_user_graph_id) {
  uint32_t origin_inner_id = INVALID_GRAPH_ID;
  if (!TryResolveDirectGraph(origin_user_graph_id, origin_inner_id)) {
    GELOGE(GE_GRAPH_GRAPH_NOT_EXIST, "Origin graph %u does not support ForkGraph.", origin_user_graph_id);
    return GE_GRAPH_GRAPH_NOT_EXIST;
  }
  if (IsGraphIdRegistered(forked_user_graph_id)) {
    GELOGE(PARAM_INVALID, "Forked Graph %u already exists.", forked_user_graph_id);
    return PARAM_INVALID;
  }
  const uint32_t forked_inner_id = graph_manager_.ReserveOrAllocGraphId(forked_user_graph_id);
  const Status ret = graph_manager_.ForkGraph(origin_inner_id, forked_inner_id);
  if (ret != SUCCESS) {
    graph_manager_.ReleaseGraphId(forked_inner_id);
    return ret;
  }
  const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  user_to_inner_graph_id_[forked_user_graph_id] = forked_inner_id;
  if (forked_inner_id != forked_user_graph_id) {
    inner_to_user_graph_id_[forked_inner_id] = forked_user_graph_id;
  }
  return SUCCESS;
}

Status UserGraphsManager::BuildGraph(uint32_t user_graph_id, const std::vector<GeTensor> &inputs,
                                     uint64_t session_id) const {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    GeRootModelPtr ge_root_model;
    return graph_manager_.BuildGraph(inner_graph_id, inputs, ge_root_model, session_id, true);
  }
  (void)inputs;
  return SUCCESS;
}

Status UserGraphsManager::RunGraphAsync(uint32_t user_graph_id, std::vector<gert::Tensor> &&inputs, uint64_t session_id,
                                        const RunAsyncCallbackV2 &callback) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.RunGraphAsync(inner_graph_id, std::move(inputs), session_id, callback);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);

  auto exe_task = MakeUnique<UserGraphExecution>(user_graph_id, std::move(inputs), callback, session_id);
  GE_ASSERT_NOTNULL(exe_task);
  user_graph_control->RunGraphAsync(exe_task);
  return SUCCESS;
}

Status UserGraphsManager::RunGraph(uint32_t user_graph_id, const std::vector<ge::Tensor> &inputs,
                                   std::vector<ge::Tensor> &outputs, uint64_t session_id) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.RunGraph(inner_graph_id, inputs, outputs, session_id);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->RunGraph(inputs, outputs, session_id);
}

Status UserGraphsManager::RunGraph(uint32_t user_graph_id, const std::vector<gert::Tensor> &inputs,
                                   std::vector<gert::Tensor> &outputs, uint64_t session_id) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.RunGraph(inner_graph_id, inputs, outputs);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->RunGraph(inputs, outputs, session_id);
}

Status UserGraphsManager::RunGraphWithStreamAsync(uint32_t user_graph_id, void *stream,
                                                  const std::vector<GeTensor> &inputs, std::vector<GeTensor> &outputs,
                                                  uint64_t session_id) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.RunGraphWithStreamAsync(inner_graph_id, stream, session_id, inputs, outputs);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->RunGraphWithStreamAsync(stream, inputs, outputs, session_id);
}

std::shared_ptr<UserGraphControl> UserGraphsManager::GetUserGraphControl(uint32_t user_graph_id) {
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  GE_ASSERT_TRUE(iter != ids_to_user_graph_ctrl_.end(), "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return iter->second;
}

Status UserGraphsManager::CompileGraph(uint32_t user_graph_id, uint64_t session_id, const vector<ge::Tensor> &inputs) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.CompileGraph(inner_graph_id, session_id, inputs);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);
  GE_ASSERT_SUCCESS(user_graph_control->CompileGraph(session_id, inputs));
  return SUCCESS;
}

Status UserGraphsManager::GetCompiledGraphSummary(uint32_t user_graph_id, CompiledGraphSummaryPtr &summary) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.GetCompiledGraphSummary(inner_graph_id, summary);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);
  summary = user_graph_control->GetCompiledGraphSummary();
  return SUCCESS;
}

Status UserGraphsManager::GetCompiledModel(uint32_t user_graph_id, ModelBufferData &model_buffer) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.GetCompiledModel(inner_graph_id, model_buffer);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_CHK_BOOL_RET_STATUS(user_graph_control != nullptr, GE_GRAPH_GRAPH_NOT_EXIST,
                         "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->GetCompiledModel(model_buffer);
}

Status UserGraphsManager::SetGraphConstMemoryBase(uint32_t user_graph_id, const void *const memory, size_t size) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.SetConstMemoryBase(inner_graph_id, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->SetGraphConstMemoryBase(memory, size);
}

Status UserGraphsManager::UpdateGraphFeatureMemoryBase(uint32_t user_graph_id, const void *const memory, size_t size) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.UpdateFeatureMemoryBase(inner_graph_id, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->UpdateGraphFeatureMemoryBase(memory, size);
}

Status UserGraphsManager::SetGraphFixedFeatureMemoryBase(uint32_t user_graph_id, MemoryType type,
                                                         const void *const memory, size_t size) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.SetFixedFeatureMemoryBase(inner_graph_id, type, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->SetGraphFixedFeatureMemoryBase(type, memory, size);
}

Status UserGraphsManager::UpdateGraphRefreshableFeatureMemoryBase(uint32_t user_graph_id, const void *const memory,
                                                                  size_t size) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.UpdateRefreshableFeatureMemoryBase(inner_graph_id, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->UpdateGraphRefreshableFeatureMemoryBase(memory, size);
}

Status UserGraphsManager::LoadGraph(const uint32_t user_graph_id, const std::map<AscendString, AscendString> &options,
                                    void *stream) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.LoadGraph(inner_graph_id, options, stream);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);
  GE_ASSERT_SUCCESS(user_graph_control->LoadGraph(options, stream));
  return SUCCESS;
}

Status UserGraphsManager::ExecuteGraphWithStreamAsync(uint32_t user_graph_id, void *stream,
                                                      const std::vector<gert::Tensor> &inputs,
                                                      std::vector<gert::Tensor> &outputs, uint64_t session_id) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.ExecuteGraphWithStreamAsync(inner_graph_id, stream, inputs, outputs);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);
  auto exe_task = MakeUnique<UserGraphExecution>(user_graph_id, inputs, nullptr, session_id);
  GE_ASSERT_NOTNULL(exe_task);
  exe_task->stream = stream;
  exe_task->session_id = session_id;
  exe_task->rt_outputs = &outputs;
  exe_task->load_options = user_graph_control->GetLoadOptions();
  GE_ASSERT_SUCCESS(user_graph_control->ExecuteGraphWithStreamAsync(std::move(exe_task)));
  return SUCCESS;
}

Status UserGraphsManager::Finalize() {
  // 锁内仅摘除容器；锁外显式 Finalize（join JIT 线程），既避免持锁 join 死锁，又保证返回前线程已收尾，
  // 不依赖 shared_ptr 最后一个持有者释放。
  std::map<uint32_t, std::shared_ptr<UserGraphControl>> to_finalize;
  {
    std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    to_finalize.swap(ids_to_user_graph_ctrl_);
    user_to_inner_graph_id_.clear();
    inner_to_user_graph_id_.clear();
  }
  for (auto &item : to_finalize) {
    GE_ASSERT_SUCCESS(item.second->Finalize());
  }
  to_finalize.clear();
  return SUCCESS;
}

Status UserGraphsManager::RemoveGraph(uint32_t user_graph_id) {
  std::shared_ptr<UserGraphControl> user_graph_control;
  uint32_t direct_inner_id = INVALID_GRAPH_ID;
  bool found_direct = false;
  uint32_t fallback_id = INVALID_GRAPH_ID;
  {
    const std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    const auto direct_iter = user_to_inner_graph_id_.find(user_graph_id);
    if (direct_iter != user_to_inner_graph_id_.end()) {
      direct_inner_id = direct_iter->second;
      found_direct = true;
      (void)inner_to_user_graph_id_.erase(direct_inner_id);
      (void)user_to_inner_graph_id_.erase(direct_iter);
    } else {
      const auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
      if (iter != ids_to_user_graph_ctrl_.end()) {
        user_graph_control = iter->second;
        (void)ids_to_user_graph_ctrl_.erase(iter);
      } else if (inner_to_user_graph_id_.count(user_graph_id) == 0U) {
        fallback_id = user_graph_id;
      }
    }
  }
  if (found_direct) {
    return graph_manager_.RemoveGraph(direct_inner_id);
  }
  if (user_graph_control != nullptr) {
    // 锁外 Finalize（可能 join JIT 线程），避免持锁 join 死锁
    GE_ASSERT_SUCCESS(user_graph_control->Finalize());
    GELOGI("Remove graph %u success.", user_graph_id);
    return SUCCESS;
  }
  if (fallback_id != INVALID_GRAPH_ID && graph_manager_.HasGraphNode(fallback_id)) {
    return graph_manager_.RemoveGraph(fallback_id);
  }
  if (EnableAutoFuse()) {
    GELOGE(PARAM_INVALID, "Failed to remove graph %u which does not exist.", user_graph_id);
    return FAILED;
  }
  return graph_manager_.RemoveGraph(fallback_id);
}

bool UserGraphsManager::GetLoadFlag(uint32_t user_graph_id) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return inner_graph_id != INVALID_GRAPH_ID && graph_manager_.GetLoadFlag(inner_graph_id);
  }
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  const auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  return (iter != ids_to_user_graph_ctrl_.end()) && iter->second->GetLoadFlag();
}

bool UserGraphsManager::GetBuildFlag(uint32_t user_graph_id) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return inner_graph_id != INVALID_GRAPH_ID && graph_manager_.GetBuildFlag(inner_graph_id);
  }
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  const auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  return (iter != ids_to_user_graph_ctrl_.end()) && iter->second->GetBuildFlag();
}

bool UserGraphsManager::IsGraphNeedRebuild(uint32_t user_graph_id) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.IsGraphNeedRebuild(inner_graph_id);
  }
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  if (iter == ids_to_user_graph_ctrl_.end()) {
    REPORT_INNER_ERR_MSG("E19999", "Graph %u does not exist and needs to be rebuilt.", user_graph_id);
    GELOGE(PARAM_INVALID, "Graph %u does not exist and needs to be rebuilt.", user_graph_id);
    return true;
  }
  return iter->second->IsUserGraphNeedRebuild();
}

Status UserGraphsManager::GetCompiledFlag(uint32_t user_graph_id, bool &flag) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.GetCompiledFlag(inner_graph_id, flag);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control);
  flag = user_graph_control->GetCompiledFlag();
  return SUCCESS;
}

Status UserGraphsManager::DumpDebugJSONPrint(uint32_t user_graph_id, uint32_t flags, AscendString &json_result) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.DumpDebugJSONPrint(inner_graph_id, flags, json_result);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control);
  return user_graph_control->DumpDebugJSONPrint(flags, json_result);
}

Status UserGraphsManager::SetCompiledFlag(uint32_t user_graph_id, bool flag) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.SetCompiledFlag(inner_graph_id, flag);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control);
  user_graph_control->SetCompiledFlag(flag);
  return SUCCESS;
}

Status UserGraphsManager::GetOmeContextByGraphId(const GraphId &graph_id, OmeContext &ome_context) const {
  GE_ASSERT_SUCCESS(graph_manager_.GetOmeContextByGraphId(graph_id, ome_context));
  return SUCCESS;
}

Status UserGraphsManager::GetRunGraphMode(uint32_t user_graph_id, RunGraphMode &mode) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.GetRunGraphMode(inner_graph_id, mode);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  mode = user_graph_control->GetRunGraphMode();
  return SUCCESS;
}

Status UserGraphsManager::SetRunGraphMode(uint32_t user_graph_id, const RunGraphMode &mode) {
  uint32_t inner_graph_id = INVALID_GRAPH_ID;
  if (TryResolveDirectGraph(user_graph_id, inner_graph_id)) {
    return graph_manager_.SetRunGraphMode(inner_graph_id, mode);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  user_graph_control->SetRunGraphMode(mode);
  return SUCCESS;
}

}  // namespace ge
