/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "jit_executor.h"

#include <checker.h>
#include "api/session/jit_execution/utils/jit_input_utils.h"
#include "framework/runtime/gert_api.h"
#include "common/memory/tensor_trans_utils.h"
#include "graph/ge_context.h"
#include "common/model/external_allocator_manager.h"
#include "graph/load/model_manager/model_manager.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"
#include "graph/utils/op_type_utils.h"
#include "graph/debug/ge_attr_define.h"
#include "acl/acl_rt.h"
#include <set>
#include <unordered_set>

#define JIT_ASSERT(exp, tsk, ...)                \
  do {                                           \
    bool tmp_ret = (exp);                        \
    if (!tmp_ret) {                              \
      std::vector<gert::Tensor> error_outputs;   \
      if ((tsk.callback) != nullptr) {           \
        tsk.callback(ge::FAILED, error_outputs); \
      }                                          \
      GE_ASSERT_TRUE(tmp_ret, __VA_ARGS__);      \
      return ::ErrorResult();                    \
    }                                            \
  } while (false)

#define JIT_ASSERT_NOTNULL(v, t, ...) JIT_ASSERT(((v) != nullptr), (t), __VA_ARGS__)
#define JIT_ASSERT_SUCCESS(v, t, ...) JIT_ASSERT(((v) == ge::SUCCESS), (t), __VA_ARGS__)
#define JIT_ASSERT_RT_OK(v, t, ...) JIT_ASSERT(((v) == 0), (t), __VA_ARGS__)

namespace ge {
namespace {
const int32_t kJitInvalidDeviceId = -1;

void InsertAllowedEpOptions(const std::map<std::string, std::string> &ep_options,
                            std::map<std::string, std::string> &options) {
  static const std::unordered_set<std::string> kAllowedEpOptions = {
      OPTION_EXEC_DYNAMIC_EXECUTE_MODE,
      OPTION_EXEC_DATA_INPUTS_SHAPE_RANGE,
      SHAPE_GENERALIZED_BUILD_MODE,
  };
  std::string skipped_keys;
  for (const auto &option : ep_options) {
    if (kAllowedEpOptions.count(option.first) > 0U) {
      options.insert(option);
    } else {
      skipped_keys += option.first + ";";
    }
  }
  if (!skipped_keys.empty()) {
    GELOGI("Skip unverified graph options in JIT CompileAndLoad, keys:[%s]", skipped_keys.c_str());
  }
}

static int32_t &GetJitThreadDeviceId() {
  thread_local int32_t tl_device_id = kJitInvalidDeviceId;
  return tl_device_id;
}

ComputeGraphPtr ResolveCompiledGraph(const GraphManager &graph_manager, uint32_t instance_id,
                                     const ComputeGraphPtr &fallback_graph) {
  GraphNodePtr graph_node;
  if (graph_manager.GetGraphNode(instance_id, graph_node) == SUCCESS && graph_node != nullptr &&
      graph_node->GetComputeGraph() != nullptr) {
    return graph_node->GetComputeGraph();
  }
  return fallback_graph;
}

static aclError SetDeviceCached(int32_t device_id) {
  auto &tl_id = GetJitThreadDeviceId();
  if (tl_id == device_id) {
    return ACL_SUCCESS;
  }
  const aclError ret = aclrtSetDevice(device_id);
  if (ret == ACL_SUCCESS) {
    tl_id = device_id;
  }
  return ret;
}

void PrepareOutputs(const ExecutionPoint &ep, std::vector<gert::Tensor> &outputs,
                    std::vector<GeTensor> &output_ge_tensors, bool need_ge_tensors = true) {
  const size_t out_num = ep.GetEpOutNum();
  outputs.resize(out_num);
  if (need_ge_tensors) {
    output_ge_tensors.resize(out_num);
  }
  for (auto &tensor : outputs) {
    tensor.SetOriginFormat(FORMAT_RESERVED);
    tensor.SetData(gert::TensorData());
  }
}

}  // namespace
// todo if host exec option, remember to handle
Status JitExecutor::CopyHostInputsToDevice(UserGraphExecution &execution_task,
                                           std::vector<gert::Tensor> &device_gert_tensors,
                                           const std::set<size_t> &keep_on_host_idxs) {
  const rtStream_t stream = execution_task.stream == nullptr ? stream_ : execution_task.stream;
  input_merge_copy_context_.SetStream(stream);
  const std::vector<gert::Tensor> &inputs = *execution_task.external_rt_inputs;
  std::vector<MemBlock *> &inputs_memblocks = execution_task.inputs_memblocks;

  // 先按原始索引拆分输入，两个压缩数组分别保持相对顺序
  std::vector<gert::Tensor> to_device_src;
  std::vector<gert::Tensor> host_vec;
  to_device_src.reserve(inputs.size());
  host_vec.reserve(keep_on_host_idxs.size());
  for (size_t i = 0U; i < inputs.size(); ++i) {
    gert::Tensor src(inputs[i].GetShape(), inputs[i].GetFormat(), inputs[i].GetDataType());
    src.MutableOriginShape() = inputs[i].GetOriginShape();
    src.MutableStorageShape() = inputs[i].GetStorageShape();
    src.MutableTensorData().ShareFrom(inputs[i].GetTensorData());
    if (keep_on_host_idxs.count(i) > 0U) {
      host_vec.emplace_back(std::move(src));
    } else {
      to_device_src.emplace_back(std::move(src));
    }
  }

  std::vector<gert::Tensor> to_device_dst;
  std::vector<MemBlock *> to_device_blocks(to_device_src.size(), nullptr);
  JIT_ASSERT_SUCCESS(TensorTransUtils::TransHostGertTensorsToDevice(*device_allocator_, to_device_src, to_device_dst,
                                                                    to_device_blocks, input_merge_copy_context_),
                     execution_task, "TransHostGertTensorsToDevice failed, input num:%zu", to_device_src.size());

  // 将处理后的两组输入映射回原始索引，并保留各自的所有权关系
  device_gert_tensors.resize(inputs.size());
  inputs_memblocks.resize(inputs.size(), nullptr);
  size_t host_pos = 0U;
  size_t device_pos = 0U;
  for (size_t i = 0U; i < inputs.size(); ++i) {
    if (keep_on_host_idxs.count(i) > 0U) {
      device_gert_tensors[i] = std::move(host_vec[host_pos++]);
      continue;
    }
    device_gert_tensors[i] = std::move(to_device_dst[device_pos]);
    inputs_memblocks[i] = to_device_blocks[device_pos];
    ++device_pos;
  }
  return SUCCESS;
}

JitExecutor::JitExecutor(GraphManager &graph_manager, UserGraphExecutionQueue &task_queue, ExecutionOrder &order,
                         CompileContext &compile_context, CompiledModelCache &cmc, std::mutex &mutex,
                         const std::map<MemoryType, std::pair<const void *, size_t>> *fixed_feature_memory_settings)
    : graph_manager_(graph_manager),
      task_queue_(task_queue),
      order_(order),
      compile_context_(compile_context),
      cmc_(cmc),
      mutex_(mutex),
      fixed_feature_memory_settings_(fixed_feature_memory_settings) {}

std::unique_ptr<JitExecutor> JitExecutor::Create(
    GraphManager &graph_manager, UserGraphExecutionQueue &task_queue, ExecutionOrder &order,
    CompileContext &compile_context, CompiledModelCache &cmc, std::mutex &mutex,
    const std::map<MemoryType, std::pair<const void *, size_t>> *fixed_feature_memory_settings) {
  auto jit = std::unique_ptr<JitExecutor>(
      new JitExecutor(graph_manager, task_queue, order, compile_context, cmc, mutex, fixed_feature_memory_settings));
  GE_ASSERT_NOTNULL(jit);

  // add rt context before create jix executor
  jit.get()->device_id_ = static_cast<int32_t>(GetContext().DeviceId());
  GE_ASSERT_RT_OK(aclrtSetDevice(jit.get()->device_id_));
  GELOGI("Set device, device id:%u.", GetContext().DeviceId());
  GE_ASSERT_RT_OK(aclrtCreateStream(&(jit.get()->stream_)));
  jit.get()->input_merge_copy_context_.SetStream(jit.get()->stream_);
  GE_ASSERT_RT_OK(aclrtSetStreamFailureMode(jit.get()->stream_, ACL_STOP_ON_FAILURE));
  // prepare allocator
  auto device_allocator = gert::AllocatorFactory::Create("usergraph", gert::kOnDeviceHbm);
  GE_ASSERT_NOTNULL(device_allocator);
  jit.get()->device_allocator_ = std::move(device_allocator);
  GE_ASSERT_SUCCESS(graph_manager.RegisterExternalAllocator(jit.get()->stream_, jit.get()->device_allocator_));
  // 对于Execute接口，子图间的output是jit内部给的，静态图场景且没有外置allocator时需要手动申请内存，上面的device_allocator是针对tf场景不考虑用户会外置allocator
  auto jit_allocator = gert::AllocatorFactory::Create("usergraph", gert::kOnDeviceHbm);
  GE_ASSERT_NOTNULL(jit_allocator);
  jit.get()->external_allocator_ = std::move(jit_allocator);
  return jit;
}

Status JitExecutor::Finalize() {
  // remove每张子图的时候需要降序进行remove，因为前一张图中的内存会给下一张内存复用，例如输出tensor，如果前一张先释放，后一张释放的时候会出现heap-use-after-free
  // 通过给jit挂外置allocator的方法必须在load
  // graph之前，因为LoadGraph接口中会默认create一个allocator，而在execute阶段会优先使用默认create的allocator 在load
  // graph之前外置allocator会导致load过程中去申请const、feature等内存，这就强制要求这个外置allocator的生命周期大于整个GE的生命周期，否则会在remove的时候释放const内存失败。所以不在JIT中外置allocator
  {
    std::lock_guard<std::mutex> locker(mutex_);
    guarded_execution_cache_.clear();
  }
  auto sorted_geps_to_inner_graph_id = SortMapByValue(geps_to_inner_ge_graph_id_, false);
  for (const auto &gep_2_id : sorted_geps_to_inner_graph_id) {
    GELOGI("[Jit]RemoveGraph %u", gep_2_id.second);
    GE_ASSERT_SUCCESS(graph_manager_.RemoveGraph(gep_2_id.second));
  }
  geps_to_inner_ge_graph_id_.clear();
  compiled_ge_graph_id_.clear();
  GE_ASSERT_RT_OK(aclrtSetDevice(device_id_));
  GE_ASSERT_SUCCESS(input_merge_copy_context_.Reset());
  GE_ASSERT_SUCCESS(graph_manager_.UnregisterExternalAllocator(stream_));
  device_allocator_ = nullptr;
  external_allocator_ = nullptr;
  GE_ASSERT_RT_OK(aclrtDestroyStream(stream_));
  GE_ASSERT_RT_OK(aclrtResetDevice(device_id_));
  return SUCCESS;
}

Status JitExecutor::CompileGraph(UserGraphExecution &task, uint64_t session_id) {
  ExecutionPoint *ep;
  GE_ASSERT_RT_OK(aclrtSetDevice(device_id_));
  std::vector<GeTensor> ge_tensors;
  GE_ASSERT_SUCCESS(TensorTransUtils::GertTensors2GeTensors(*task.external_rt_inputs, ge_tensors));
  GE_ASSERT_SUCCESS(order_.FirstPoint(ge_tensors, ep));
  GELOGD("Get EP[%ld] of USER_GRAPH[%u] for CompileGraph", ep->GetId(), task.user_graph_id);

  std::vector<Tensor> tensors;
  for (auto ge_tensor : ge_tensors) {
    tensors.emplace_back(TensorAdapter::AsTensor(ge_tensor));
  }
  // 共享锁保护 GuardCheckCache 读写与图属性访问，与池线程的执行路径互斥
  GuardedExecutionPoint *gep = nullptr;
  {
    std::lock_guard<std::mutex> locker(mutex_);
    // CompileGraph uses descriptor-only inputs. Mark inputs that execution will move to host
    // before FindOrCreateGuarded copies the sliced graph; there is no device data to copy here.
    const std::set<size_t> &need_host_idxs = ep->GetSlicedNeedHostIdxs();
    for (const auto &node : ep->GetSlicedGraph()->GetInputNodes()) {
      if (node == nullptr) {
        continue;
      }
      const auto &op_desc = node->GetOpDesc();
      GE_ASSERT_NOTNULL(op_desc);
      int32_t data_index = -1;
      (void)AttrUtils::GetInt(op_desc, ATTR_NAME_INDEX, data_index);
      if (data_index >= 0 && static_cast<size_t>(data_index) < task.external_rt_inputs->size() &&
          need_host_idxs.count(static_cast<size_t>(data_index)) > 0U) {
        (void)AttrUtils::SetBool(op_desc, ATTR_NAME_HOST_TENSOR_AS_MODEL_INPUT, true);
      }
    }
    gep = ep->FindOrCreateGuarded(*task.external_rt_inputs);
    GE_ASSERT_NOTNULL(gep);
    GELOGD("Get GEP[compiled_graph_id:%u] [compiled? %d] of EP[%ld] USER_GRAPH[%u].", gep->GetCompiledGraphId(),
           gep->Compiled(), ep->GetId(), task.user_graph_id);
    GE_ASSERT_SUCCESS(Compile(tensors, gep, session_id));
  }
  if (!ep->IsLast()) {
    GELOGD("Get EP[%ld] of USER_GRAPH[%u] is not last, need compile whole graph", ep->GetId(), task.user_graph_id);
    return ge::GE_GRAPH_NOT_BUILT;
  }
  return SUCCESS;
}

Status JitExecutor::LoadGraph(UserGraphExecution &task) {
  ExecutionPoint *ep;
  GE_ASSERT_RT_OK(aclrtSetDevice(device_id_));
  aclrtStream const stream = (task.stream == nullptr) ? stream_ : task.stream;
  std::vector<GeTensor> ge_tensors;
  GE_ASSERT_SUCCESS(TensorTransUtils::GertTensors2GeTensors(*task.external_rt_inputs, ge_tensors));
  GE_ASSERT_SUCCESS(order_.FirstPoint(ge_tensors, ep));
  GELOGD("Get EP[%ld] of USER_GRAPH[%u] for LoadGraph", ep->GetId(), task.user_graph_id);

  uint32_t instance_id = 0U;
  {
    // 共享锁保护 GuardCheckCache 读与 geps 映射访问，与池线程执行路径互斥
    std::lock_guard<std::mutex> locker(mutex_);
    auto gep = ep->FindGuarded(*task.external_rt_inputs);
    JIT_ASSERT(JIT_GEP_COMPILED(gep), task, "Guard does not exist or is not compiled, EP[%ld], USER_GRAPH[%u]",
               ep->GetId(), task.user_graph_id);
    GELOGD("Get GEP[compiled_graph_id:%u] [compiled? %d] of EP[%ld] USER_GRAPH[%u].", gep->GetCompiledGraphId(),
           gep->Compiled(), ep->GetId(), task.user_graph_id);
    auto iter = geps_to_inner_ge_graph_id_.find(gep);
    GE_ASSERT_TRUE(iter != geps_to_inner_ge_graph_id_.end());
    instance_id = iter->second;
  }

  GE_ASSERT_SUCCESS(compile_context_.Load(instance_id, task.load_options, stream));
  return SUCCESS;
}

Status JitExecutor::RunWithCallback(UserGraphExecution &&task) {
  JIT_ASSERT_NOTNULL(task.external_rt_inputs, task);
  const auto fast_ret = TryExecuteWithoutProcessWithCallback(task);
  if (fast_ret != ge::UNSUPPORTED) {
    return fast_ret;
  }
  ExecutionPoint *ep;
  GE_ASSERT_RT_OK(SetDeviceCached(device_id_));

  std::vector<GeTensor> ge_tensors;  // 首张 EP 的切图输入(仅在 ep 为空、需要 FirstPoint 时使用)
  ep = order_.GetFirstPoint();
  if (ep == nullptr) {
    JIT_ASSERT_SUCCESS(TensorTransUtils::GertTensors2GeTensors(*task.external_rt_inputs, ge_tensors), task);
    JIT_ASSERT_SUCCESS(order_.FirstPoint(ge_tensors, ep), task);
  }
  GELOGD("Get EP[%ld] of USER_GRAPH[%u]", ep->GetId(), task.user_graph_id);
  // EP0 输入预处理结果：cond/值依赖 need-host 输入保留在 host，其余 H2D 到 device
  std::vector<gert::Tensor> tensors0;
  GE_MAKE_GUARD(free_input_mem, [&task]() { (void)JitInputUtils::FreeInputsAllocByJit(task.inputs_memblocks); });
  // need-host 集合已在 EP0 创建时固化，直接复用，无需每轮加锁/扫图
  // 失败回调/日志已由 CopyHostInputsToDevice 内的 JIT_ASSERT 完成，这里只透传错误码
  const Status copy_ret = CopyHostInputsToDevice(task, tensors0, ep->GetSlicedNeedHostIdxs());
  if (copy_ret != ge::SUCCESS) {
    return copy_ret;
  }
  GE_MAKE_GUARD(sync_input_merge, [this]() { (void)input_merge_copy_context_.Synchronize(); });

  // 当前 EP 的编译/执行输入：首张由 tensors0 构建，并对非 host 的 need 输入(cond ∪ 值依赖)做 sync + D2H，
  // 保证交给 guard 匹配/符号化的 need 输入为 host placement；之后每轮复用上一张 EP 输出 D2H 得到的输入。
  std::vector<gert::Tensor> inputs;
  JIT_ASSERT_SUCCESS(JitInputUtils::BuildByHostIdxs(tensors0, ep->GetSlicedNeedHostIdxs(), inputs, stream_), task);
  std::vector<gert::Tensor> tensors1;  // 输出缓冲(单缓冲复用：inputs 持有上一张输出数据的 share，重置不会误释放)
  auto outputs = &tensors1;

  while (ep != nullptr) {
    // refresh_ge_tensors = !HasNextPoint：下一张尚未切好时才刷新切图输入(最后一张该值也为真，
    // 但外层 remaining==nullptr 会跳过填充/切图)
    const bool refresh_ge_tensors = !order_.HasNextPoint(*ep);
    // ge_tensors 为循环外复用的持久缓冲：需要时才 resize 到 out_num，避免每轮重新分配描述符向量
    PrepareOutputs(*ep, *outputs, ge_tensors, refresh_ge_tensors);
    GE_ASSERT_SUCCESS(ProcessAndExecuteGraphAsync(task, stream_, inputs, *outputs, ep));
    // 非最后一张时，为下一张图准备输入：对边界 need 输出(cond ∪ 值依赖)做一次 sync + D2H。
    std::vector<gert::Tensor> next_inputs;
    if (ep->GetRemainingGraph() != nullptr) {
      JIT_ASSERT_SUCCESS(JitInputUtils::BuildByHostIdxs(*outputs, ep->GetRemainingNeedHostIdxs(), next_inputs, stream_),
                         task);
      // 需要切图时，原地把 next_inputs 转成携带 host 值的 GeTensor(ge_tensors 已 resize 到 out_num)
      if (refresh_ge_tensors) {
        for (size_t i = 0U; i < ge_tensors.size(); ++i) {
          JIT_ASSERT_SUCCESS(TensorTransUtils::GertTensor2GeTensor(next_inputs[i], ge_tensors[i]), task);
        }
      }
    }
    // 推进到下一张(最后一张时 NextPoint 返回 nullptr，由 while 条件退出)
    JIT_ASSERT_SUCCESS(order_.NextPoint(*ep, ge_tensors, ep), task);
    if (ep != nullptr) {
      inputs = std::move(next_inputs);
    }
  }
  JIT_ASSERT_RT_OK(aclrtSynchronizeStream(stream_), task);
  input_merge_copy_context_.NotifyStreamSynchronized(stream_);
  GE_CHECK_NOTNULL(task.callback);
  std::vector<gert::Tensor> host_tensors;  // 最终输出(D2H 后)
  GE_ASSERT_SUCCESS(TensorTransUtils::TransGertTensorsToHost(*outputs, host_tensors));
  task.callback(SUCCESS, host_tensors);
  return SUCCESS;
}

Status JitExecutor::Execute(UserGraphExecution &&task) {
  const auto ret = TryExecuteWithoutProcess(task);
  if (ret != ge::UNSUPPORTED) {
    return ret;
  }
  GE_ASSERT_NOTNULL(task.external_rt_inputs);
  ExecutionPoint *ep;
  GE_ASSERT_RT_OK(SetDeviceCached(device_id_));
  rtStream_t const stream = (task.stream == nullptr) ? stream_ : task.stream;
  const bool has_allocator = (ExternalAllocatorManager::GetExternalAllocator(stream) != nullptr);

  const auto first_ep = order_.GetFirstPoint();
  std::vector<GeTensor> ge_tensors;
  if (first_ep == nullptr) {
    for (const auto &rt_tensor : *task.external_rt_inputs) {
      GeTensor ge_tensor;
      GE_ASSERT_SUCCESS(TensorTransUtils::TransRtTensorToGeTensor(rt_tensor, ge_tensor));
      ge_tensors.emplace_back(std::move(ge_tensor));
    }
    GE_ASSERT_SUCCESS(order_.FirstPoint(ge_tensors, ep));
  } else {
    ep = first_ep;
  }
  GELOGD("Get EP[%ld] of USER_GRAPH[%u]", ep->GetId(), task.user_graph_id);

  // 首张 EP 的编译输入：EP0 sliced 图的 need-host 集合已在创建时固化，用它做 share + sync + D2H(无锁、无图访问)
  // 当前 EP 的编译/执行输入(need 输入为 host)
  std::vector<gert::Tensor> inputs;
  GE_ASSERT_SUCCESS(
      JitInputUtils::BuildByHostIdxs(*task.external_rt_inputs, ep->GetSlicedNeedHostIdxs(), inputs, stream));

  std::vector<gert::Tensor> tensors0;  // 输出缓冲(单缓冲复用；最后一张会用 task.rt_outputs)
  auto outputs = &tensors0;

  while (ep != nullptr) {
    // refresh_ge_tensors = !HasNextPoint：下一张尚未切好时才刷新切图输入(最后一张该值也为真，
    // 但外层 remaining==nullptr 会跳过填充/切图)
    const bool refresh_ge_tensors = !order_.HasNextPoint(*ep);
    PrepareOutputs(*ep, *outputs, ge_tensors, refresh_ge_tensors);
    if (ep->IsLast()) {
      outputs = task.rt_outputs;
    }
    const bool need_malloc = (!has_allocator && !ep->IsLast());
    GE_ASSERT_SUCCESS(ProcessAndExecuteGraphAsync(task, stream, inputs, *outputs, ep, need_malloc));
    task.load_options.clear();
    // 非最后一张时，为下一张图准备输入：对边界 need 输出(cond ∪ 值依赖)做一次 sync + D2H。
    std::vector<gert::Tensor> next_inputs;
    if (ep->GetRemainingGraph() != nullptr) {
      GE_ASSERT_SUCCESS(JitInputUtils::BuildByHostIdxs(*outputs, ep->GetRemainingNeedHostIdxs(), next_inputs, stream));
      // 需要切图时，原地把 next_inputs 转成携带 host 值的 GeTensor(ge_tensors 已 resize 到 out_num)
      if (refresh_ge_tensors) {
        for (size_t i = 0U; i < ge_tensors.size(); ++i) {
          GE_ASSERT_SUCCESS(TensorTransUtils::GertTensor2GeTensor(next_inputs[i], ge_tensors[i]));
        }
      }
    }
    // 推进到下一张(最后一张时 NextPoint 返回 nullptr，由 while 条件退出)
    GE_ASSERT_SUCCESS(order_.NextPoint(*ep, ge_tensors, ep));
    if (ep != nullptr) {
      inputs = std::move(next_inputs);
    }
  }
  return SUCCESS;
}

Status JitExecutor::MallocOutputsForStatic(uint32_t guarded_ep_instance_id, const GuardedExecutionPoint *gep,
                                           std::vector<gert::Tensor> &outputs) {
  CompiledGraphSummaryPtr summary{nullptr};
  GE_ASSERT_SUCCESS(graph_manager_.GetCompiledGraphSummary(guarded_ep_instance_id, summary));
  if (summary->IsStatic()) {
    // 只有静态的slice graph需要手动申请output内存，动态的ge内部会申请
    GraphNodePtr graph_node = make_shared<GraphNode>(guarded_ep_instance_id);
    graph_node->SetComputeGraph(gep->GetGraph());
    GE_ASSERT_SUCCESS(ModelManager::GetInstance().MallocOutputsMemory(guarded_ep_instance_id, graph_node,
                                                                      guarded_ep_instance_id, stream_, outputs));
  }
  return SUCCESS;
}

// 调用方必须已持有共享锁 mutex_：内部访问共享 sliced graph 属性与 GuardCheckCache。
// 独立加锁会导致与 ProcessAndExecuteGraphAsync 的外层锁重入死锁。
Status JitExecutor::GetOrCompileGuardedExecutionPoint(UserGraphExecution &task,
                                                      const std::vector<gert::Tensor> &compile_inputs,
                                                      ExecutionPoint *ep, rtStream_t stream,
                                                      GuardedExecutionInfo &execution_info) {
  GuardedExecutionCacheEntry cache_entry;
  const bool auto_load = task.callback != nullptr || task.auto_load_compiled_graph;
  {
    const auto cache_it = guarded_execution_cache_.find(ep);
    if (cache_it != guarded_execution_cache_.end()) {
      cache_entry = cache_it->second;
    }
  }

  if (cache_entry.valid) {
    execution_info.gep = ep->FindGuardedByCompiledGraphId(cache_entry.compiled_graph_id, compile_inputs);
    if (JIT_GEP_COMPILED(execution_info.gep)) {
      execution_info.instance_id = cache_entry.instance_id;
      if (auto_load && !graph_manager_.GetLoadFlag(execution_info.instance_id)) {
        GE_ASSERT_SUCCESS(ApplyFixedFeatureMemory(execution_info.instance_id));
        GE_ASSERT_SUCCESS(compile_context_.Load(execution_info.instance_id, task.load_options, stream));
      }
      return SUCCESS;
    }
  }

  execution_info.gep = ep->FindOrCreateGuarded(compile_inputs);
  JIT_ASSERT_NOTNULL(execution_info.gep, task);
  if (!execution_info.gep->Compiled()) {
    JIT_ASSERT_SUCCESS(JitInputUtils::MarkHostTensorInputs(execution_info.gep->GetGraph(), compile_inputs), task);
  }
  GELOGD("Get GEP[compiled_graph_id:%u] [compiled? %d] of EP[%ld] USER_GRAPH[%u], session_id:%llu.",
         execution_info.gep->GetCompiledGraphId(), execution_info.gep->Compiled(), ep->GetId(), task.user_graph_id,
         task.session_id);

  JIT_ASSERT_SUCCESS(CompileAndLoad(compile_inputs, execution_info.gep, execution_info.instance_id, stream,
                                    task.load_options, task.session_id, auto_load),
                     task);
  guarded_execution_cache_[ep] = {true, execution_info.gep->GetCompiledGraphId(), execution_info.instance_id};
  return SUCCESS;
}

Status JitExecutor::ProcessAndExecuteGraphAsync(UserGraphExecution &task, const rtStream_t stream,
                                                const std::vector<gert::Tensor> &compile_inputs,
                                                std::vector<gert::Tensor> &outputs, ExecutionPoint *ep,
                                                bool need_malloc_output) {
  // compile_inputs 由调用方提前完成 cond/值符号化输入的批量 D2H(见 JitInputUtils::BuildByHostIdxs)。
  // host 输入打标由 GetOrCompileGuardedExecutionPoint 在待编译 GEP 的拷贝图上执行，稳态不再修改 sliced graph。
  GuardedExecutionInfo execution_info;
  {
    // mutex_ 为所有 executor 共享：互斥保护共享 sliced graph 的属性写、GuardCheckCache
    // 读写与 GEP 编译(编译期间 CopyComputeGraph 读图，与属性写并发会破坏 protobuf)。
    // 设备执行(ExecuteGraphWithStreamAsync)与流同步在锁外，保留并发度。
    std::lock_guard<std::mutex> locker(mutex_);
    // 待编译GEP在函数内基于compile_inputs完成host打标，已编译GEP直接复用其编译图属性
    GE_ASSERT_SUCCESS(GetOrCompileGuardedExecutionPoint(task, compile_inputs, ep, stream, execution_info));
    GELOGD("ExecuteGraphWithStreamAsync GEP[ins_id:%u] of EP[%ld] USER_GRAPH[%u].", execution_info.instance_id,
           execution_info.gep->GetOwnerEp()->GetId(), task.user_graph_id);
    // value-dependent/cond 输入编译时若需 malloc output，必须在持锁段内完成以避免 GEP 淘汰竞态
    if (need_malloc_output) {
      GE_ASSERT_SUCCESS(MallocOutputsForStatic(execution_info.instance_id, execution_info.gep, outputs));
    }
  }
  GE_ASSERT_RT_OK(SetDeviceCached(device_id_));
  // value-dependent/cond 输入在调用方(固化集合 + JitInputUtils::BuildByHostIdxs)中已被 D2H 为 host tensor，
  // guard 匹配与 GEP 编译均建立在该 host 假设上（符号化推导从 host 数据取值）。执行阶段必须传入同一份 compile_inputs，
  // 由执行器按 host placement 消化（RT2 动态图走 alloc+H2D，静态图走随路拷贝）。
  // 若此处传入原始 device inputs，会形成"编译假设 host、执行传入 device"的 placement 不一致：
  // 真机环境下执行链路按 host 语义消费该输入时解引用 device 地址，导致主进程 coredump。
  JIT_ASSERT_SUCCESS(
      graph_manager_.ExecuteGraphWithStreamAsync(execution_info.instance_id, stream, compile_inputs, outputs), task);
  return SUCCESS;
}

Status JitExecutor::TryExecuteWithoutProcessWithCallback(UserGraphExecution &task) {
  // 快路径可能被派发到未执行过完整路径的池线程(thread_local 设备缓存为空)，后续
  // CopyHostInputsToDevice/ExecuteGraphWithStreamAsync/模型内 UpdateForExecute 的
  // aclrtMemcpyAsync 均依赖当前线程设备上下文，必须先设置，否则 rt 调用失败
  GE_ASSERT_RT_OK(SetDeviceCached(device_id_));
  const auto first_ep = order_.GetFirstPoint();
  if (first_ep == nullptr || !first_ep->IsLast()) {
    return ge::UNSUPPORTED;
  }
  rtStream_t const stream = (task.stream == nullptr) ? stream_ : task.stream;
  // mutex_ 为所有 executor 共享：保护共享 sliced graph 的属性惰性缓存写与 GuardCheckCache
  // 的并发读写(FindGuarded 更新 priority / FindOrCreateGuarded 写+sort)。设备执行在锁外，保证并发度。
  uint32_t instance_id = 0U;
  // need-host 集合已在 EP0 创建时固化，直接复用，无需每轮扫图/计算。
  const std::set<size_t> &keep_on_host_idxs = first_ep->GetSlicedNeedHostIdxs();
  bool inputs_on_host = false;
  {
    std::lock_guard<std::mutex> locker(mutex_);
    JitInputUtils::FastPathInputsOnHost(*task.external_rt_inputs, keep_on_host_idxs, inputs_on_host);
    if (inputs_on_host) {
      const auto gep = first_ep->FindGuarded(*(task.external_rt_inputs));
      JIT_RETURN_IF_GEP_NOT_COMPILED(gep, ge::UNSUPPORTED);
      const auto iter = geps_to_inner_ge_graph_id_.find(gep);
      if (iter == geps_to_inner_ge_graph_id_.end()) {
        return ge::UNSUPPORTED;
      }
      instance_id = iter->second;
      if (!graph_manager_.GetLoadFlag(instance_id)) {
        GELOGI("Graph id:%u is compiled but not loaded, fall back to JIT processing.", instance_id);
        return ge::UNSUPPORTED;
      }
    }
  }
  if (!inputs_on_host) {
    return ge::UNSUPPORTED;
  }
  GELOGI("Graph id:%u fast path with callback, no JIT process.", instance_id);

  // keep_on_host_idxs(cond ∪ value-dependent)与编译时打 host 标的集合一致：这些输入必须以 host
  // placement 传给模型(随路拷贝按 host 语义消费)，其余输入 H2D 到 device
  std::vector<gert::Tensor> device_inputs;
  const Status copy_ret = CopyHostInputsToDevice(task, device_inputs, keep_on_host_idxs);
  if (copy_ret != ge::SUCCESS) {
    // 输入搬运失败是真实错误，不是"快路径不适用"：回调与日志已由 CopyHostInputsToDevice 内的
    // JIT_ASSERT 完成，这里只释放已分配的 device 内存并透传错误码，避免二次回调。
    (void)JitInputUtils::FreeInputsAllocByJit(task.inputs_memblocks);
    return copy_ret;
  }
  GE_MAKE_GUARD(free_fast_input_mem, [&task]() { (void)JitInputUtils::FreeInputsAllocByJit(task.inputs_memblocks); });
  GE_MAKE_GUARD(sync_fast_input_merge, [this]() { (void)input_merge_copy_context_.Synchronize(); });

  std::vector<gert::Tensor> fast_outputs;
  std::vector<GeTensor> unused_ge_tensors;
  PrepareOutputs(*first_ep, fast_outputs, unused_ge_tensors, false);
  JIT_ASSERT_SUCCESS(graph_manager_.ExecuteGraphWithStreamAsync(instance_id, stream, device_inputs, fast_outputs),
                     task);
  JIT_ASSERT_RT_OK(aclrtSynchronizeStream(stream), task);
  input_merge_copy_context_.NotifyStreamSynchronized(stream);
  GE_CHECK_NOTNULL(task.callback);
  std::vector<gert::Tensor> host_tensors;
  JIT_ASSERT_SUCCESS(TensorTransUtils::TransGertTensorsToHost(fast_outputs, host_tensors), task);
  task.callback(SUCCESS, host_tensors);
  return SUCCESS;
}

Status JitExecutor::TryExecuteWithoutProcess(UserGraphExecution &task) {
  // 与 TryExecuteWithoutProcessWithCallback 同理：快路径线程必须先设置设备上下文
  GE_ASSERT_RT_OK(SetDeviceCached(device_id_));
  const auto first_ep = order_.GetFirstPoint();
  if (first_ep == nullptr || !first_ep->IsLast()) {
    return ge::UNSUPPORTED;
  }
  rtStream_t const stream = (task.stream == nullptr) ? stream_ : task.stream;
  // 共享锁保护 GuardCheckCache 并发读写，见 TryExecuteWithoutProcessWithCallback
  uint32_t instance_id = 0U;
  bool inputs_on_host = false;
  {
    std::lock_guard<std::mutex> locker(mutex_);
    // need-host 集合已在 EP0 创建时固化，直接复用，无需每轮扫图/计算。
    JitInputUtils::FastPathInputsOnHost(*task.external_rt_inputs, first_ep->GetSlicedNeedHostIdxs(), inputs_on_host);
    if (inputs_on_host) {
      GELOGD("Get EP[%ld] of USER_GRAPH[%u] for fast path", first_ep->GetId(), task.user_graph_id);
      const auto gep = first_ep->FindGuarded(*(task.external_rt_inputs));
      JIT_RETURN_IF_GEP_NOT_COMPILED(gep, ge::UNSUPPORTED);
      const auto iter = geps_to_inner_ge_graph_id_.find(gep);
      if (iter == geps_to_inner_ge_graph_id_.end()) {
        return ge::UNSUPPORTED;
      }
      instance_id = iter->second;
      if (!graph_manager_.GetLoadFlag(instance_id)) {
        GELOGI("Graph id:%u is compiled but not loaded, fall back to JIT processing.", instance_id);
        return ge::UNSUPPORTED;
      }
    }
  }
  if (!inputs_on_host) {
    return ge::UNSUPPORTED;
  }
  GELOGD("Graph id:%u No need Execute with Jit process.", instance_id);
  JIT_ASSERT_SUCCESS(
      graph_manager_.ExecuteGraphWithStreamAsync(instance_id, stream, *(task.external_rt_inputs), *(task.rt_outputs)),
      task);
  return SUCCESS;
}

// 调用方必须已持有共享锁 mutex_（见 CompileGraph/CompileAndLoad 调用方）
Status JitExecutor::Compile(const std::vector<ge::Tensor> &inputs, GuardedExecutionPoint *gep, uint64_t session_id) {
  if (!gep->Compiled()) {
    auto instance_id = compile_context_.GenNewGraphId();
    GELOGI("Start to compile GEP[%u] for EP[%ld].", instance_id, gep->GetOwnerEp()->GetId());
    GE_ASSERT_TRUE(geps_to_inner_ge_graph_id_.emplace(gep, instance_id).second);

    std::map<std::string, std::string> options;
    GE_ASSERT_SUCCESS(cmc_.CreateKeyOptionForGuardedExecutionPoint(gep, options));
    const std::map<std::string, std::string> &ep_options = gep->GetOwnerEp()->GetEpGraphOptions();
    options.insert(ep_options.begin(), ep_options.end());
    GE_ASSERT_SUCCESS(compile_context_.Compile(instance_id, gep->GetGraph(), inputs, options, session_id),
                      "GEP:%u, EP:%ld, session_id:%llu", instance_id, gep->GetOwnerEp()->GetId(), session_id);
    GE_ASSERT_RT_OK(SetDeviceCached(device_id_));
    compiled_ge_graph_id_.emplace_back(instance_id);
    GE_ASSERT_TRUE(gep->SetCompiled(instance_id, ResolveCompiledGraph(graph_manager_, instance_id, gep->GetGraph())));
  }
  return SUCCESS;
}

Status JitExecutor::CompileAndLoad(const std::vector<gert::Tensor> &inputs, GuardedExecutionPoint *gep,
                                   uint32_t &instance_id, const rtStream_t stream,
                                   const std::map<AscendString, AscendString> &load_options, uint64_t session_id,
                                   bool auto_load_compiled_graph) {
  /*
   * | epm status    | instance exists | instance does not exist |
   * |---------------|-----------------|--------------------|
   * | not compiled  | ERROR           | compile + load     |
   * | compiled      | load            | fork + load        |
   * | loaded        | do nothing      | ERROR              |
   *
   *  NOTE: The "Compiled & Instance Exists" scenario represents a cache aged case,
   *        which has not been implemented yet.
   */
  // todo handle mutex here
  // compile and load need to lock mutex_
  // find instance just read mutex
  if (!gep->Compiled()) {
    instance_id = compile_context_.GenNewGraphId();
    GELOGI("Start to compile GEP[%u] for EP[%ld], session_id: %llu.", instance_id, gep->GetOwnerEp()->GetId(),
           session_id);
    GE_ASSERT_TRUE(geps_to_inner_ge_graph_id_.emplace(gep, instance_id).second);

    std::map<std::string, std::string> options;
    GE_ASSERT_SUCCESS(cmc_.CreateKeyOptionForGuardedExecutionPoint(gep, options));
    const std::map<std::string, std::string> &ep_options = gep->GetOwnerEp()->GetEpGraphOptions();
    InsertAllowedEpOptions(ep_options, options);
    GE_ASSERT_SUCCESS(compile_context_.Compile(instance_id, gep->GetGraph(), inputs, options, session_id),
                      "GEP:%u, EP:%ld, session_id:%llu", instance_id, gep->GetOwnerEp()->GetId(), session_id);
    GE_ASSERT_RT_OK(SetDeviceCached(device_id_));
    // todo 编译失败的时候，需要处理死锁问题
    compiled_ge_graph_id_.emplace_back(instance_id);
    GE_ASSERT_TRUE(gep->SetCompiled(instance_id, ResolveCompiledGraph(graph_manager_, instance_id, gep->GetGraph())));
    GE_ASSERT_TRUE(gep->Match(inputs), "Guard self-check failed before loading model, instance id: %u", instance_id);
    GE_ASSERT_SUCCESS(ApplyFixedFeatureMemory(instance_id));
    GE_ASSERT_SUCCESS(compile_context_.Load(instance_id, load_options, stream));
  } else {
    auto iter = geps_to_inner_ge_graph_id_.find(gep);
    if (iter == geps_to_inner_ge_graph_id_.end()) {
      instance_id = compile_context_.GenNewGraphId();
      GE_ASSERT_SUCCESS(compile_context_.Fork(gep->GetCompiledGraphId(), instance_id));
      GE_ASSERT_RT_OK(SetDeviceCached(device_id_));
      GE_ASSERT_SUCCESS(ApplyFixedFeatureMemory(instance_id));
      GE_ASSERT_SUCCESS(compile_context_.Load(instance_id, load_options, stream));
      GE_ASSERT_TRUE(geps_to_inner_ge_graph_id_.emplace(gep, instance_id).second);
      gep->SetForked(instance_id);
    } else {
      instance_id = iter->second;
      if (auto_load_compiled_graph && !graph_manager_.GetLoadFlag(instance_id)) {
        GE_ASSERT_SUCCESS(ApplyFixedFeatureMemory(instance_id));
        GE_ASSERT_SUCCESS(compile_context_.Load(instance_id, load_options, stream));
      }
    }
  }
  return SUCCESS;
}

Status JitExecutor::ApplyFixedFeatureMemory(uint32_t instance_id) const {
  if (fixed_feature_memory_settings_ == nullptr) {
    return SUCCESS;
  }
  for (const auto &setting : *fixed_feature_memory_settings_) {
    GE_CHK_STATUS_RET(graph_manager_.SetFixedFeatureMemoryBase(instance_id, setting.first, setting.second.first,
                                                               setting.second.second),
                      "Apply fixed feature memory base failed, instance_id:%u, type:%d", instance_id,
                      static_cast<int32_t>(setting.first));
    GELOGI("Apply fixed feature memory base success, instance_id:%u, type:%d, memory:%p, size:%zu bytes", instance_id,
           static_cast<int32_t>(setting.first), setting.second.first, setting.second.second);
  }
  return SUCCESS;
}

bool JitExecutor::IsUserGraphNeedRebuild() {
  return std::any_of(compiled_ge_graph_id_.cbegin(), compiled_ge_graph_id_.cend(), [this](uint32_t graph_id) {
    const auto is_graph_need_rebuild = compile_context_.IsGraphNeedRebuild(graph_id);
    GELOGD("Graph instance id %u need rebuild : %d", graph_id, is_graph_need_rebuild);
    return is_graph_need_rebuild;
  });
}
}  // namespace ge
