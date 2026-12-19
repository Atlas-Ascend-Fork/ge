/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "user_graph_ctrl.h"
#include <algorithm>
#include "common/memory/tensor_trans_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/tensor_adapter.h"
#include "ge_context.h"
#include "formats/utils/formats_trans_utils.h"

#define JIT_CTRL_ASSERT(exp, ...)           \
  do {                                      \
    bool tmp_ret = (exp);                   \
    if (!tmp_ret) {                         \
      (void)Finalize();                     \
      GE_ASSERT_TRUE(tmp_ret, __VA_ARGS__); \
      return ::ErrorResult();               \
    }                                       \
  } while (false)

#define JIT_CTRL_ASSERT_NOTNULL(v, ...) JIT_CTRL_ASSERT(((v) != nullptr), __VA_ARGS__)
#define JIT_CTRL_ASSERT_TRUE(v, ...) JIT_CTRL_ASSERT(((v)), __VA_ARGS__)
#define JIT_CTRL_ASSERT_SUCCESS(v, ...) JIT_CTRL_ASSERT(((v) == ge::SUCCESS), __VA_ARGS__)
#define JIT_CTRL_ASSERT_RT_OK(v, ...) JIT_CTRL_ASSERT(((v) == 0), __VA_ARGS__)
namespace ge {
namespace {
std::string UserGraphExecutionToString(const std::unique_ptr<UserGraphExecution> &task) {
  std::stringstream ss;
  if ((task != nullptr) && (task->external_rt_inputs != nullptr)) {
    ss << "ExeTask inputs_size: [" << task->external_rt_inputs->size() << "],";
    for (size_t i = 0U; i < task->external_rt_inputs->size(); ++i) {
      const auto &gert_tensor = task->external_rt_inputs->at(i);
      ss << i << ":[";
      ss << "shape:[" << formats::GertShapeToString(gert_tensor.GetStorageShape()) << "],";
      ss << "origin_shape:[" << formats::GertShapeToString(gert_tensor.GetOriginShape()) << "],";
      ss << "format:[" << TypeUtils::FormatToSerialString(gert_tensor.GetStorageFormat()) << "],";
      ss << "origin_format:[" << TypeUtils::FormatToSerialString(gert_tensor.GetOriginFormat()) << "],";
      ss << "dtype:[" << TypeUtils::DataTypeToSerialString(gert_tensor.GetDataType()) << "]";
      ss << "]";
    }
  }
  return ss.str();
}

void SyncOutputTensorDesc(const gert::Tensor &src, GeTensor &dst) {
  GeTensorDesc &desc = dst.MutableTensorDesc();
  desc.SetShape(TensorTransUtils::ContructGeShapeFromRtShape(src.GetStorageShape()));
  desc.SetOriginShape(TensorTransUtils::ContructGeShapeFromRtShape(src.GetOriginShape()));
  desc.SetDataType(src.GetDataType());
  desc.SetFormat(src.GetStorageFormat());
  desc.SetOriginFormat(src.GetOriginFormat());
  const Placement placement =
      gert::TensorPlacementUtils::IsOnHost(src.GetPlacement()) ? kPlacementHost : kPlacementDevice;
  desc.SetPlacement(placement);
}

void RejectTask(const UserGraphExecution *task) {
  if (task != nullptr && task->callback != nullptr) {
    std::vector<gert::Tensor> outputs;
    task->callback(GE_GRAPH_GRAPH_NOT_EXIST, outputs);
  }
}

}  // namespace
Status JitExecutorPool::AddJitExecutor(unique_ptr<JitExecutor> &jit_executor) {
  auto idle_executor = jit_executor.get();
  size_t total_num = 0U;
  {
    std::lock_guard<std::mutex> locker(executors_mutex_);
    executors.emplace_back(std::move(jit_executor));
    total_num = executors.size();
  }
  {
    std::lock_guard<std::mutex> idle_locker(idle_mutex_);
    idle_executors.push(idle_executor);
    idle_executor_count_.fetch_add(1U);
  }
  GELOGD("Add new jit executor, total num is %zu.", total_num);
  NotifyIdle();
  return SUCCESS;
}

JitExecutor *JitExecutorPool::GetIdleExecutor() {
  std::lock_guard<std::mutex> locker(idle_mutex_);
  if (idle_executors.empty()) {
    return nullptr;
  }
  auto idle_executor = idle_executors.top();
  idle_executors.pop();
  idle_executor_count_.fetch_sub(1U);
  return idle_executor;
}

void JitExecutorPool::BackToIdle(JitExecutor *jit_executor) {
  {
    std::lock_guard<std::mutex> locker(idle_mutex_);
    idle_executors.push(jit_executor);
    idle_executor_count_.fetch_add(1U);
  }
  NotifyIdle();
}

size_t JitExecutorPool::GetIdleExecutorCount() const {
  return idle_executor_count_.load();
}

void JitExecutorPool::SetIdleNotifier(const std::function<void()> &notifier) {
  idle_notifier_ = notifier;
}

void JitExecutorPool::NotifyIdle() {
  if (idle_notifier_) {
    idle_notifier_();
  }
}

Status JitExecutorPool::Finalize() {
  std::lock_guard<std::mutex> locker(executors_mutex_);
  for (const auto &executor : executors) {
    GE_ASSERT_SUCCESS(executor->Finalize());
  }
  executors.clear();
  return SUCCESS;
}
size_t JitExecutorPool::Size() {
  std::lock_guard<std::mutex> locker(executors_mutex_);
  return executors.size();
}
bool JitExecutorPool::IsGraphNeedRebuild() {
  std::lock_guard<std::mutex> locker(executors_mutex_);
  for (const auto &executor : executors) {
    if (executor->IsUserGraphNeedRebuild()) {
      return true;
    }
  }
  return false;
}

Status UserGraphControl::Finalize() {
  GELOGD("Start to finalize user graph ctrl of %u", user_graph_id_);
  {
    const std::lock_guard<std::mutex> locker(add_execution_mutex_);
    thread_is_stopped_.store(true);
  }
  exe_cv_.notify_all();
  if (user_graph_exe_thread_.joinable()) {
    user_graph_exe_thread_.join();
  }
  {
    std::unique_lock<std::mutex> lock(in_flight_mutex_);
    in_flight_cv_.wait(lock, [this]() { return in_flight_tasks_ == 0U; });
  }
  jit_exe_thread_pool_.Destroy();
  GE_ASSERT_SUCCESS(jit_executor_pool_.Finalize());
  GE_ASSERT_SUCCESS(cmc_.SaveCache(order_));
  return SUCCESS;
}

Status UserGraphControl::DumpDebugJSONPrint(uint32_t flags, AscendString &json_result) {
  uint32_t graph_instance_id = 0U;
  GE_CHK_STATUS_RET_NOLOG(GetCompiledGraphId(graph_instance_id));
  return graph_manager_.DumpDebugJSONPrint(graph_instance_id, flags, json_result);
}

Status UserGraphControl::RunGraph(const std::vector<ge::Tensor> &inputs, std::vector<ge::Tensor> &outputs,
                                  uint64_t session_id) {
  std::vector<gert::Tensor> gert_inputs;
  GE_ASSERT_SUCCESS(TensorTransUtils::Tensors2GertTensors(inputs, gert_inputs));
  std::vector<gert::Tensor> gert_outputs;
  GE_ASSERT_SUCCESS(RunGraphJit(gert_inputs, gert_outputs, session_id));
  return TensorTransUtils::GertTensors2Tensors(gert_outputs, outputs);
}

Status UserGraphControl::RunGraph(const std::vector<gert::Tensor> &inputs, std::vector<gert::Tensor> &outputs,
                                  uint64_t session_id) {
  return RunGraphJit(inputs, outputs, session_id);
}

Status UserGraphControl::RunGraphJit(const std::vector<gert::Tensor> &inputs, std::vector<gert::Tensor> &outputs,
                                     uint64_t session_id) {
  GE_ASSERT_TRUE(jit_executor_pool_.Size() > 0U, "No JIT executor for user graph %u", user_graph_id_);
  JitExecutor *jit_executor = nullptr;
  {
    std::unique_lock<std::mutex> lock(add_execution_mutex_);
    while ((jit_executor = jit_executor_pool_.GetIdleExecutor()) == nullptr) {
      GE_ASSERT_TRUE(!thread_is_stopped_.load());
      exe_cv_.wait(lock);
    }
  }
  GE_MAKE_GUARD(jit_executor_to_idle, ([this, jit_executor]() { jit_executor_pool_.BackToIdle(jit_executor); }));
  outputs.clear();
  const RunAsyncCallbackV2 callback = [&outputs](Status status, std::vector<gert::Tensor> &result) {
    if (status == SUCCESS) {
      outputs = std::move(result);
    }
  };
  UserGraphExecution task(user_graph_id_, inputs, callback, session_id);
  task.load_options = GetLoadOptions();
  const auto ret = jit_executor->RunWithCallback(std::move(task));
  if (ret == SUCCESS) {
    user_graph_loaded_.store(true);
    user_graph_built_.store(true);
  }
  return ret;
}

Status UserGraphControl::RunGraphWithStreamAsync(void *stream, const std::vector<GeTensor> &inputs,
                                                 std::vector<GeTensor> &outputs, uint64_t session_id) {
  std::vector<gert::Tensor> rt_inputs;
  std::vector<gert::Tensor> rt_outputs;
  GE_ASSERT_SUCCESS(TensorTransUtils::GeTensors2GertTensors(inputs, rt_inputs));
  GE_ASSERT_SUCCESS(TensorTransUtils::GeTensors2GertTensors(outputs, rt_outputs));
  auto task = MakeUnique<UserGraphExecution>(user_graph_id_, rt_inputs, nullptr, session_id);
  GE_ASSERT_NOTNULL(task);
  task->stream = stream;
  task->rt_outputs = &rt_outputs;
  task->auto_load_compiled_graph = true;
  task->load_options = GetLoadOptions();
  GE_ASSERT_SUCCESS(ExecuteGraphWithStreamAsync(std::move(task)));
  if (outputs.empty()) {
    GE_ASSERT_SUCCESS(TensorTransUtils::GertTensors2GeTensors(rt_outputs, outputs));
  } else {
    GE_ASSERT_TRUE(outputs.size() == rt_outputs.size());
    for (size_t i = 0U; i < outputs.size(); ++i) {
      const uint8_t *const user_addr = outputs[i].GetData().data();
      if (user_addr != nullptr && rt_outputs[i].GetAddr() == user_addr) {
        SyncOutputTensorDesc(rt_outputs[i], outputs[i]);
      } else {
        GE_ASSERT_SUCCESS(TensorTransUtils::GertTensor2GeTensor(rt_outputs[i], outputs[i].GetTensorDesc(), outputs[i]));
      }
    }
  }
  return SUCCESS;
}

RunGraphMode UserGraphControl::GetRunGraphMode() const {
  return run_graph_mode_;
}

void UserGraphControl::SetRunGraphMode(const RunGraphMode &mode) {
  run_graph_mode_ = mode;
}

Status UserGraphControl::AddGraphInstance() {
  auto jit_executor = JitExecutor::Create(graph_manager_, executions_, order_, compile_context_, cmc_, compile_mutex_,
                                          &fixed_feature_memory_settings_);
  JIT_CTRL_ASSERT_NOTNULL(jit_executor, "[UserGraph:%u]Failed to create jit executor instance.", user_graph_id_);
  JIT_CTRL_ASSERT_SUCCESS(jit_executor_pool_.AddJitExecutor(jit_executor));
  const size_t size = jit_executor_pool_.Size();
  jit_exe_thread_pool_.GrowTo(static_cast<uint32_t>(std::min<size_t>(size, kDefaultJitExeThreadPoolSize)));
  GELOGD("[AddGraphInstance]Add new jit executor for graph[%u], total instance is %zu.", user_graph_id_, size);
  return SUCCESS;
}

void UserGraphControl::RunGraphAsync(std::unique_ptr<UserGraphExecution> &task) {
  GELOGI("RunGraphAsync USER_GRAPH[%u] with %s", user_graph_id_, UserGraphExecutionToString(task).c_str());
  bool accepted = false;
  {
    std::lock_guard<std::mutex> lock(add_execution_mutex_);
    if (!thread_is_stopped_.load()) {
      executions_.push(std::move(task));
      accepted = true;
    }
  }
  if (!accepted) {
    RejectTask(task.get());
    return;
  }
  exe_cv_.notify_one();
}

void UserGraphControl::SetLoadOptions(const std::map<AscendString, AscendString> &load_options) {
  std::unique_lock<std::mutex> lock(options_mutex_);
  load_options_ = load_options;
}

std::map<AscendString, AscendString> UserGraphControl::GetLoadOptions() const {
  std::unique_lock<std::mutex> lock(options_mutex_);
  return load_options_;
}

Status UserGraphControl::CompileCompleteGraph(uint64_t session_id, const std::vector<ge::Tensor> &inputs) {
  // 共享锁保护整图 CopyComputeGraph(读原图)与图 id 生成，与池线程执行路径对原图的属性写互斥
  std::lock_guard<std::mutex> locker(compile_mutex_);
  auto iter = user_graph_id_to_ins_id.find(user_graph_id_);
  uint32_t instance_id = 0;
  if (iter == user_graph_id_to_ins_id.end()) {
    instance_id = compile_context_.GenNewGraphId();
    ComputeGraphPtr new_graph = MakeShared<ComputeGraph>(order_.GetUserGraph().compute_graph->GetName());
    GE_ASSERT_NOTNULL(new_graph);
    GE_ASSERT_SUCCESS(GraphUtils::CopyComputeGraph(order_.GetUserGraph().compute_graph, new_graph));
    Graph graph_to_add = GraphUtilsEx::CreateGraphFromComputeGraph(new_graph);
    GE_ASSERT_SUCCESS(
        graph_manager_.AddGraph(instance_id, graph_to_add, order_.GetUserGraph().graph_options, domi::GetContext()));
    user_graph_id_to_ins_id.emplace(user_graph_id_, instance_id);
  } else {
    instance_id = iter->second;
  }
  GELOGD("CompileGraph by inner session user_graph_id:%u instance_id:%u.", user_graph_id_, instance_id);
  return graph_manager_.CompileGraph(instance_id, session_id, inputs);
}

/*
 * CompileGraph接口必须要对整图进行编译，因为GetCompiledGraphSummary需要获取整图编译的结果，所以如果有切图的情况都不需要进入jit的流程，因此该接口的行为如下：
 * 1、对于图的data节点为静态tensor：a.不会切图的情况下(没有二三四类算子)在jit中正常生成EP、GEP进行编译；
 *                                b.会切图的情况下，生成对于的ins id进行一次整图编译，在jit流程中只编译第一张slice graph
 * 2、对于图的data节点为动态tensor：a.不会切图的情况下，生成对于的ins
 * id直接进行整图编译，不进入jit流程(因为通过动态tensor构造的hint产生的符号以及guard没有意义，后面执行时还是要根据input重编译，因此也不需要进入jit流程)
 *                                b.会切图的情况下，生成对于的ins id直接进行整图编译，不进入jit流程
 */
Status UserGraphControl::CompileGraph(uint64_t session_id, const std::vector<ge::Tensor> &inputs) {
  bool is_unknown_input_shape{false};
  const auto &hint_inputs = order_.GetInputTensors(is_unknown_input_shape);
  if (is_unknown_input_shape) {
    GELOGI("CompileGraph dynamic graph %u need compile whole graph not by JIT.", user_graph_id_);
    GE_ASSERT_SUCCESS(CompileCompleteGraph(session_id, inputs));
    // 动态图完成整图编译，标记为已构建
    user_graph_built_.store(true);
    return SUCCESS;
  }
  std::vector<gert::Tensor> provided_inputs;
  const std::vector<gert::Tensor> *compile_inputs = &hint_inputs;
  if (!inputs.empty()) {
    GE_ASSERT_SUCCESS(TensorTransUtils::Tensors2GertTensors(inputs, provided_inputs));
    compile_inputs = &provided_inputs;
  }
  auto compile_task = MakeUnique<UserGraphExecution>(user_graph_id_, *compile_inputs, nullptr, session_id);
  GE_ASSERT_NOTNULL(compile_task);

  GELOGI("CompileGraph USER_GRAPH[%u] with %s", user_graph_id_, UserGraphExecutionToString(compile_task).c_str());
  auto jit_executor = jit_executor_pool_.GetIdleExecutor();
  JIT_CTRL_ASSERT_NOTNULL(jit_executor);
  auto ret = jit_executor->CompileGraph(*compile_task, session_id);
  jit_executor_pool_.BackToIdle(jit_executor);
  if (ret == ge::GE_GRAPH_NOT_BUILT) {
    GELOGI("CompileGraph graph %u need compile whole graph not by JIT.", user_graph_id_);
    GE_ASSERT_SUCCESS(CompileCompleteGraph(session_id, inputs));
  } else {
    GE_ASSERT_SUCCESS(ret);
  }
  // JIT/整图编译成功；v2 已合并 BuildGraph 与 CompileGraph，构建状态以本接口为准
  user_graph_built_.store(true);
  return SUCCESS;
}

CompiledGraphSummaryPtr UserGraphControl::GetCompiledGraphSummary() {
  CompiledGraphSummaryPtr ret{nullptr};
  auto iter = user_graph_id_to_ins_id.find(user_graph_id_);
  if (iter != user_graph_id_to_ins_id.end()) {
    GE_ASSERT_SUCCESS(graph_manager_.GetCompiledGraphSummary(iter->second, ret));
    return ret;
  }

  uint32_t graph_id = 0U;
  if (GetCompiledGraphId(graph_id) != SUCCESS) {
    GELOGI("compiled graph id unavailable, user_graph_id:%u", user_graph_id_);
    return nullptr;
  }
  GELOGI("get summary, user_graph_id:%u, compiled_graph_id:%u", user_graph_id_, graph_id);
  GE_ASSERT_SUCCESS(compile_context_.GetCompiledGraphSummary(graph_id, ret));
  return ret;
}

Status UserGraphControl::GetCompiledModel(ModelBufferData &model_buffer) {
  uint32_t graph_id = 0U;
  GE_CHK_STATUS_RET_NOLOG(GetCompiledGraphId(graph_id));
  return graph_manager_.GetCompiledModel(graph_id, model_buffer);
}

Status UserGraphControl::GetCompiledGraphId(uint32_t &graph_id) {
  const auto instance_it = user_graph_id_to_ins_id.find(user_graph_id_);
  if (instance_it != user_graph_id_to_ins_id.end()) {
    graph_id = instance_it->second;
    GELOGI("fallback mapping, user_graph_id:%u, compiled_graph_id:%u", user_graph_id_, graph_id);
    return SUCCESS;
  }

  // 共享锁保护 GetInputTensors 惰性构造与 GuardCheckCache 读，与池线程执行路径互斥
  std::lock_guard<std::mutex> locker(compile_mutex_);
  bool is_unknown_input_shape{false};
  const auto &inputs = order_.GetInputTensors(is_unknown_input_shape);
  if (is_unknown_input_shape) {
    GELOGI("dynamic graph has no fallback mapping, user_graph_id:%u", user_graph_id_);
    return GE_GRAPH_NOT_BUILT;
  }
  ExecutionPoint *ep = order_.GetFirstPoint();
  if ((ep == nullptr) || !ep->IsLast()) {
    GELOGI("graph is not whole graph, user_graph_id:%u", user_graph_id_);
    return GE_GRAPH_NOT_BUILT;
  }
  auto *gep = ep->FindGuarded(inputs);
  if (!JIT_GEP_COMPILED(gep)) {
    GELOGI("GEP is not compiled, user_graph_id:%u", user_graph_id_);
    return GE_GRAPH_NOT_BUILT;
  }
  graph_id = gep->GetCompiledGraphId();
  GELOGI("JIT mapping, user_graph_id:%u, compiled_graph_id:%u", user_graph_id_, graph_id);
  return SUCCESS;
}

Status UserGraphControl::SetGraphConstMemoryBase(const void *const memory, size_t size) {
  uint32_t graph_id = 0U;
  GE_CHK_STATUS_RET(GetCompiledGraphId(graph_id),
                    "[UserGraph:%u]Get compiled graph id failed before setting const memory base.", user_graph_id_);
  GELOGI("SetGraphConstMemoryBase, user_graph_id:%u, graph_id:%u, memory:%p, size:%zu", user_graph_id_, graph_id,
         memory, size);
  return graph_manager_.SetConstMemoryBase(graph_id, memory, size);
}

Status UserGraphControl::UpdateGraphFeatureMemoryBase(const void *const memory, size_t size) {
  uint32_t graph_id = 0U;
  GE_CHK_STATUS_RET(GetCompiledGraphId(graph_id),
                    "[UserGraph:%u]Get compiled graph id failed before updating feature memory base.", user_graph_id_);
  GELOGI("UpdateGraphFeatureMemoryBase, user_graph_id:%u, graph_id:%u, memory:%p, size:%zu", user_graph_id_, graph_id,
         memory, size);
  return graph_manager_.UpdateFeatureMemoryBase(graph_id, memory, size);
}

Status UserGraphControl::SetGraphFixedFeatureMemoryBase(MemoryType type, const void *const memory, size_t size) {
  uint32_t graph_id = 0U;
  GE_CHK_STATUS_RET(GetCompiledGraphId(graph_id),
                    "[UserGraph:%u]Get compiled graph id failed before setting fixed feature memory base.",
                    user_graph_id_);
  GELOGI(
      "SetGraphFixedFeatureMemoryBaseWithType, user_graph_id:%u, graph_id:%u, type:%d, memory:%p, "
      "size:%zu",
      user_graph_id_, graph_id, type, memory, size);
  fixed_feature_memory_settings_[type] = std::make_pair(memory, size);
  return graph_manager_.SetFixedFeatureMemoryBase(graph_id, type, memory, size);
}

Status UserGraphControl::UpdateGraphRefreshableFeatureMemoryBase(const void *const memory, size_t size) {
  uint32_t graph_id = 0U;
  GE_CHK_STATUS_RET(GetCompiledGraphId(graph_id),
                    "[UserGraph:%u]Get compiled graph id failed before updating refreshable feature memory base.",
                    user_graph_id_);
  GELOGI("UpdateGraphRefreshableFeatureMemoryBase, user_graph_id:%u, graph_id:%u, memory:%p, size:%zu", user_graph_id_,
         graph_id, memory, size);
  return graph_manager_.UpdateRefreshableFeatureMemoryBase(graph_id, memory, size);
}

Status UserGraphControl::LoadGraph(const std::map<AscendString, AscendString> &options, void *stream) {
  SetLoadOptions(options);
  bool is_unknown_input_shape{false};
  const auto &inputs = order_.GetInputTensors(is_unknown_input_shape);
  if (is_unknown_input_shape) {
    GELOGI("CompileGraph dynamic graph %u skip.", user_graph_id_);
    // 动态图实际加载延迟到执行期（JIT 惰性加载），标记为无需再预加载
    user_graph_loaded_.store(true);
    return SUCCESS;
  }
  auto load_task = MakeUnique<UserGraphExecution>(user_graph_id_, inputs, nullptr, INVALID_SESSION_ID);
  GE_ASSERT_NOTNULL(load_task);
  load_task->stream = stream;
  load_task->load_options = options;

  GELOGI("LoadGraph USER_GRAPH[%u] with %s", user_graph_id_, UserGraphExecutionToString(load_task).c_str());
  auto jit_executor = jit_executor_pool_.GetIdleExecutor();
  JIT_CTRL_ASSERT_NOTNULL(jit_executor);
  GELOGD("Start to LoadGraph");
  const auto ret = jit_executor->LoadGraph(*load_task);
  jit_executor_pool_.BackToIdle(jit_executor);
  if (ret == SUCCESS) {
    // 真实加载成功，说明 GEP 已编译并已加载，同步回写构建/加载状态
    user_graph_loaded_.store(true);
    user_graph_built_.store(true);
  }
  return ret;
}

Status UserGraphControl::ExecuteGraphWithStreamAsync(std::unique_ptr<UserGraphExecution> task) {
  GELOGI("ExecuteGraphWithStreamAsync USER_GRAPH[%u] with %s", user_graph_id_,
         UserGraphExecutionToString(task).c_str());
  auto jit_executor = jit_executor_pool_.GetIdleExecutor();
  JIT_CTRL_ASSERT_NOTNULL(jit_executor);
  GELOGD("Start to ExecuteGraphWithStreamAsync");
  auto ret = jit_executor->Execute(std::move(*task));
  jit_executor_pool_.BackToIdle(jit_executor);
  if (ret == SUCCESS) {
    // JIT 执行路径已完成惰性编译+加载，回写状态避免后续重复 CompileGraph/LoadGraph
    user_graph_loaded_.store(true);
    user_graph_built_.store(true);
  }
  return ret;
}

void UserGraphControl::FinishInFlightTask() {
  bool all_done = false;
  {
    const std::lock_guard<std::mutex> lock(in_flight_mutex_);
    --in_flight_tasks_;
    all_done = in_flight_tasks_ == 0U;
  }
  if (all_done) {
    in_flight_cv_.notify_all();
  }
}

void UserGraphControl::ExecuteUserGraph() {
  std::unique_lock<std::mutex> lock(add_execution_mutex_);
  while (true) {
    // 阻塞等待"有任务且有空闲执行器"，避免空闲或停机 drain 期间自旋空跑占 CPU
    exe_cv_.wait(lock, [this]() {
      return (thread_is_stopped_.load() && (executions_.empty() || jit_executor_pool_.Size() == 0U)) ||
             (!executions_.empty() && jit_executor_pool_.GetIdleExecutorCount() > 0U);
    });
    if (thread_is_stopped_.load() && executions_.empty()) {
      break;
    }
    if (thread_is_stopped_.load() && jit_executor_pool_.Size() == 0U) {
      std::vector<std::unique_ptr<UserGraphExecution>> dropped_tasks;
      while (!executions_.empty()) {
        dropped_tasks.emplace_back(std::move(executions_.front()));
        executions_.pop();
      }
      lock.unlock();
      for (const auto &dropped_task : dropped_tasks) {
        RejectTask(dropped_task.get());
      }
      break;
    }
    auto jit_executor = jit_executor_pool_.GetIdleExecutor();
    if (jit_executor == nullptr) {
      // 执行器可能刚被同步接口抢走，继续等待下一次通知
      continue;
    }
    std::shared_ptr<UserGraphExecution> exe_task = std::move(executions_.front());
    executions_.pop();
    GELOGD("Start to commit user graph execution task");
    auto ge_context = ge::GetThreadLocalContext();
    lock.unlock();
    {
      const std::lock_guard<std::mutex> in_flight_lock(in_flight_mutex_);
      ++in_flight_tasks_;
    }
    auto fut = jit_exe_thread_pool_.commit([this, executor = jit_executor, task = exe_task, ge_context]() {
      GELOGI("Start to commit user graph execution task in thread");
      GE_MAKE_GUARD(finish_task, ([this, executor]() {
                      jit_executor_pool_.BackToIdle(executor);
                      FinishInFlightTask();
                    }));
      ge::GetThreadLocalContext() = ge_context;
      const Status ret_status = executor->RunWithCallback(std::move(*task));
      if (ret_status != SUCCESS) {
        REPORT_INNER_ERR_MSG("E19999", "UserGraph %u run failed.", user_graph_id_);
        GELOGE(ret_status, "[UserGraphCtrl][RunGraphAsync] UserGraph %u run failed", user_graph_id_);
      }
    });
    if (!fut.valid()) {
      GELOGE(GRAPH_FAILED, "Failed to commit new task.");
      jit_executor_pool_.BackToIdle(jit_executor);
      FinishInFlightTask();
      RejectTask(exe_task.get());
    }
    lock.lock();
  }
}

bool UserGraphControl::GetCompiledFlag() const {
  return compiled_flag_;
}

bool UserGraphControl::GetLoadFlag() const {
  return user_graph_loaded_.load();
}

bool UserGraphControl::GetBuildFlag() const {
  return user_graph_built_.load();
}

void UserGraphControl::SetCompiledFlag(bool flag) {
  compiled_flag_ = flag;
}

bool UserGraphControl::IsUserGraphNeedRebuild() {
  const auto is_need_rebuild = jit_executor_pool_.IsGraphNeedRebuild();
  GELOGI("Graph instance id %u need rebuild : %d", user_graph_id_, is_need_rebuild);
  return is_need_rebuild;
}
}  // namespace ge
