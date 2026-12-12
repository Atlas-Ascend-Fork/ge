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
Status UserGraphsManager::IsExecuteGraph(uint32_t user_graph_id, bool &is_execute_graph) const {
  if (EnableAutoFuse()) {
    // AutoFuse 下用户图 id 只登记在 ids_to_user_graph_ctrl_ 中，未注册到底层 graph_manager_。
    // 先查用户图，命中则直接判定，避免对未注册的 id 调用 GetGraphNode 触发 error 日志。
    std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    if (ids_to_user_graph_ctrl_.find(user_graph_id) != ids_to_user_graph_ctrl_.end()) {
      is_execute_graph = false;
      return SUCCESS;
    }
  }

  // 增加判断graphId是否有注册对应的graphNode，避免直接调用GetGraphNode报ERROR日志
  if (!graph_manager_.HasGraphNode(user_graph_id)) {
    is_execute_graph = false;
    return SUCCESS;
  }

  GraphNodePtr graph_node;
  const auto ret = graph_manager_.GetGraphNode(user_graph_id, graph_node);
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
    std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    if (ids_to_user_graph_ctrl_.find(graph_id) != ids_to_user_graph_ctrl_.end()) {
      return true;
    }
  }
  return graph_manager_.HasGraphNode(graph_id);
}

Status UserGraphsManager::AddGraph(uint32_t user_graph_id, const Graph &graph,
                                   const std::map<std::string, std::string> &options) {
  const bool is_execute_graph = GraphUtilsEx::IsExecuteGraph(graph);
  if (is_execute_graph || !EnableAutoFuse()) {
    return graph_manager_.AddGraph(user_graph_id, graph, options, domi::GetContext());
  }
  auto compute_graph = GraphUtilsEx::GetComputeGraph(graph);
  GE_ASSERT_NOTNULL(compute_graph);
  GE_ASSERT_SUCCESS(graph_manager_.ModifyDataIndex(graph, options));
  SetLocalOmgContext(domi::GetContext());
  GetThreadLocalContext().SetGraphOption(options);
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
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

Status UserGraphsManager::BuildGraph(uint32_t user_graph_id, const std::vector<GeTensor> &inputs,
                                     uint64_t session_id) const {
  if (!EnableAutoFuse()) {
    GeRootModelPtr ge_root_model;
    return graph_manager_.BuildGraph(user_graph_id, inputs, ge_root_model, session_id, true);
  }
  (void)user_graph_id;
  (void)inputs;
  return SUCCESS;
}

Status UserGraphsManager::RunGraphAsync(uint32_t user_graph_id, std::vector<gert::Tensor> &&inputs, uint64_t session_id,
                                        const RunAsyncCallbackV2 &callback) {
  if (!EnableAutoFuse()) {
    return graph_manager_.RunGraphAsync(user_graph_id, std::move(inputs), session_id, callback);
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
  if (!EnableAutoFuse()) {
    return graph_manager_.RunGraph(user_graph_id, inputs, outputs, session_id);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->RunGraph(inputs, outputs, session_id);
}

Status UserGraphsManager::RunGraph(uint32_t user_graph_id, const std::vector<gert::Tensor> &inputs,
                                   std::vector<gert::Tensor> &outputs, uint64_t session_id) {
  if (!EnableAutoFuse()) {
    return graph_manager_.RunGraph(user_graph_id, inputs, outputs);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->RunGraph(inputs, outputs, session_id);
}

Status UserGraphsManager::RunGraphWithStreamAsync(uint32_t user_graph_id, void *stream,
                                                  const std::vector<GeTensor> &inputs, std::vector<GeTensor> &outputs,
                                                  uint64_t session_id) {
  if (!EnableAutoFuse()) {
    return graph_manager_.RunGraphWithStreamAsync(user_graph_id, stream, session_id, inputs, outputs);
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
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph || !EnableAutoFuse()) {
    return graph_manager_.CompileGraph(user_graph_id, session_id, inputs);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);
  GE_ASSERT_SUCCESS(user_graph_control->CompileGraph(session_id, inputs));
  return SUCCESS;
}

Status UserGraphsManager::GetCompiledGraphSummary(uint32_t user_graph_id, CompiledGraphSummaryPtr &summary) {
  if (!EnableAutoFuse()) {
    return graph_manager_.GetCompiledGraphSummary(user_graph_id, summary);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);
  summary = user_graph_control->GetCompiledGraphSummary();
  return SUCCESS;
}

Status UserGraphsManager::SetGraphConstMemoryBase(uint32_t user_graph_id, const void *const memory, size_t size) {
  if (!EnableAutoFuse()) {
    return graph_manager_.SetConstMemoryBase(user_graph_id, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->SetGraphConstMemoryBase(memory, size);
}

Status UserGraphsManager::UpdateGraphFeatureMemoryBase(uint32_t user_graph_id, const void *const memory, size_t size) {
  if (!EnableAutoFuse()) {
    return graph_manager_.UpdateFeatureMemoryBase(user_graph_id, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->UpdateGraphFeatureMemoryBase(memory, size);
}

Status UserGraphsManager::SetGraphFixedFeatureMemoryBase(uint32_t user_graph_id, MemoryType type,
                                                         const void *const memory, size_t size) {
  if (!EnableAutoFuse()) {
    return graph_manager_.SetFixedFeatureMemoryBase(user_graph_id, type, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->SetGraphFixedFeatureMemoryBase(type, memory, size);
}

Status UserGraphsManager::UpdateGraphRefreshableFeatureMemoryBase(uint32_t user_graph_id, const void *const memory,
                                                                  size_t size) {
  if (!EnableAutoFuse()) {
    return graph_manager_.UpdateRefreshableFeatureMemoryBase(user_graph_id, memory, size);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  return user_graph_control->UpdateGraphRefreshableFeatureMemoryBase(memory, size);
}

Status UserGraphsManager::LoadGraph(const uint32_t user_graph_id, const std::map<AscendString, AscendString> &options,
                                    void *stream) {
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph || !EnableAutoFuse()) {
    return graph_manager_.LoadGraph(user_graph_id, options, stream);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u], session[]", user_graph_id);
  GE_ASSERT_SUCCESS(user_graph_control->LoadGraph(options, stream));
  return SUCCESS;
}

Status UserGraphsManager::ExecuteGraphWithStreamAsync(uint32_t user_graph_id, void *stream,
                                                      const std::vector<gert::Tensor> &inputs,
                                                      std::vector<gert::Tensor> &outputs, uint64_t session_id) {
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph) {
    return graph_manager_.ExecuteGraphWithStreamAsync(user_graph_id, stream, inputs, outputs);
  }
  if (!EnableAutoFuse()) {
    return graph_manager_.ExecuteGraphWithStreamAsync(user_graph_id, stream, inputs, outputs);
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
  }
  for (auto &item : to_finalize) {
    GE_ASSERT_SUCCESS(item.second->Finalize());
  }
  to_finalize.clear();
  return SUCCESS;
}

Status UserGraphsManager::RemoveGraph(uint32_t user_graph_id) {
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph) {
    return graph_manager_.RemoveGraph(user_graph_id);
  }
  if (!EnableAutoFuse()) {
    std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    return graph_manager_.RemoveGraph(user_graph_id);
  }
  std::shared_ptr<UserGraphControl> user_graph_control;
  {
    std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
    auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
    if (iter == ids_to_user_graph_ctrl_.end()) {
      GELOGE(PARAM_INVALID, "Failed to remove graph %u which does not exist.", user_graph_id);
      return FAILED;
    }
    user_graph_control = iter->second;
    (void)ids_to_user_graph_ctrl_.erase(iter);
  }
  // 锁外 Finalize（可能 join JIT 线程），避免持锁 join 死锁
  GE_ASSERT_SUCCESS(user_graph_control->Finalize());
  GELOGI("Remove graph %u success.", user_graph_id);
  return SUCCESS;
}

bool UserGraphsManager::GetLoadFlag(uint32_t user_graph_id) {
  if (!EnableAutoFuse()) {
    return graph_manager_.GetLoadFlag(user_graph_id);
  }
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  const auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  return (iter != ids_to_user_graph_ctrl_.end()) && iter->second->GetLoadFlag();
}

bool UserGraphsManager::GetBuildFlag(uint32_t user_graph_id) {
  if (!EnableAutoFuse()) {
    return graph_manager_.GetBuildFlag(user_graph_id);
  }
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  const auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  return (iter != ids_to_user_graph_ctrl_.end()) && iter->second->GetBuildFlag();
}

bool UserGraphsManager::IsGraphNeedRebuild(uint32_t user_graph_id) {
  if (!EnableAutoFuse()) {
    return graph_manager_.IsGraphNeedRebuild(user_graph_id);
  }
  std::lock_guard<std::mutex> locker(user_graph_ctrl_mutex_);
  auto iter = ids_to_user_graph_ctrl_.find(user_graph_id);
  if (iter == ids_to_user_graph_ctrl_.end()) {
    REPORT_INNER_ERR_MSG("E19999", "Graph:%u does not exist, check rebuild invalid", user_graph_id);
    GELOGE(PARAM_INVALID, "Graph %u needs rebuild when it does not exist.", user_graph_id);
    return true;
  }
  return iter->second->IsUserGraphNeedRebuild();
}

Status UserGraphsManager::GetCompiledFlag(uint32_t user_graph_id, bool &flag) {
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph) {
    return graph_manager_.GetCompiledFlag(user_graph_id, flag);
  }
  if (!EnableAutoFuse()) {
    return graph_manager_.GetCompiledFlag(user_graph_id, flag);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control);
  flag = user_graph_control->GetCompiledFlag();
  return SUCCESS;
}

Status UserGraphsManager::DumpDebugJSONPrint(uint32_t user_graph_id, uint32_t flags, AscendString &json_result) {
  if (EnableAutoFuse()) {
    auto user_graph_control = GetUserGraphControl(user_graph_id);
    GE_ASSERT_NOTNULL(user_graph_control);
    return user_graph_control->DumpDebugJSONPrint(flags, json_result);
  }
  return graph_manager_.DumpDebugJSONPrint(user_graph_id, flags, json_result);
}

Status UserGraphsManager::SetCompiledFlag(uint32_t user_graph_id, bool flag) {
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph) {
    return graph_manager_.SetCompiledFlag(user_graph_id, flag);
  }
  if (!EnableAutoFuse()) {
    return graph_manager_.SetCompiledFlag(user_graph_id, flag);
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
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph) {
    return graph_manager_.GetRunGraphMode(user_graph_id, mode);
  }
  if (!EnableAutoFuse()) {
    return graph_manager_.GetRunGraphMode(user_graph_id, mode);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  mode = user_graph_control->GetRunGraphMode();
  return SUCCESS;
}

Status UserGraphsManager::SetRunGraphMode(uint32_t user_graph_id, const RunGraphMode &mode) {
  bool is_execute_graph = false;
  GE_CHK_STATUS_RET(IsExecuteGraph(user_graph_id, is_execute_graph));
  if (is_execute_graph) {
    return graph_manager_.SetRunGraphMode(user_graph_id, mode);
  }
  if (!EnableAutoFuse()) {
    return graph_manager_.SetRunGraphMode(user_graph_id, mode);
  }
  auto user_graph_control = GetUserGraphControl(user_graph_id);
  GE_ASSERT_NOTNULL(user_graph_control, "Failed to find user graph ctrl of graph[%u]", user_graph_id);
  user_graph_control->SetRunGraphMode(mode);
  return SUCCESS;
}

}  // namespace ge
