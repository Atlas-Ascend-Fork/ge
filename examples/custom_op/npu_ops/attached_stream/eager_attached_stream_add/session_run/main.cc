/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

/**
 * @file main.cc
 * @brief Eager 辅流申请与资源申报在线执行入口
 *
 * 编译并加载一张 Add 图，更换输入重放两轮并逐元素检查 z = x + y；
 * 同时断言编译摘要的流数等于预期值（逻辑流数 + 编译期申报的辅流 key 数）。
 */

#include <cmath>
#include <cstdlib>
#include <map>
#include <memory>
#include <random>
#include <vector>

#include "acl/acl_rt.h"
#include "ge/ge_api.h"
#include "ge/ge_graph_compile_summary.h"
#include "graph.h"
#include "ops_proto_legacy.h"
#include "tensor.h"
#include "types.h"
#include "add_custom.h"
#include "utils/log.h"

using ge::Operator;

extern "C" bool ReleaseAttachedStreamAddEvents();

namespace {
constexpr int64_t kDim = 8192;  // 8K 元素，8 个 block
constexpr int64_t kNumElements = kDim;
constexpr size_t kDataSizeBytes = static_cast<size_t>(kNumElements) * sizeof(float);
constexpr uint32_t kGraphId = 0U;
constexpr uint32_t kRunIters = 2U;  // 两轮推理，每轮更换输入
constexpr int kNumInputs = 2;
constexpr uint32_t kRandomSeed = 42U;
constexpr float kErrorTolerance = 1e-5f;
// GetStreamNum = 流分配器为本图分配的逻辑流数 + DeclareResourceUsage 申报的辅流 key 数（按 key 去重）。
// 本图（Data + Data -> EagerAttachedStreamAddOp）的逻辑流数为 2，算子申报 1 个 key（eager_aux），预期 3。
constexpr size_t kLogicStreamNum = 2U;
constexpr size_t kReportedAttachedStreamKeys = 1U;
constexpr size_t kExpectedStreamNum = kLogicStreamNum + kReportedAttachedStreamKeys;

std::unique_ptr<ge::Graph> BuildGraph() {
  ge::TensorDesc input_desc(ge::Shape({kDim}), ge::FORMAT_ND, ge::DT_FLOAT);

  auto data_x = ge::op::Data("data_x");
  data_x.update_input_desc_x(input_desc);
  data_x.update_output_desc_y(input_desc);
  auto data_y = ge::op::Data("data_y");
  data_y.update_input_desc_x(input_desc);
  data_y.update_output_desc_y(input_desc);

  std::vector<Operator> inputs = {data_x, data_y};
  auto add = ge::op::EagerAttachedStreamAddOp("attached_stream_add").set_input_x(data_x).set_input_y(data_y);
  std::vector<Operator> outputs = {add};
  auto graph = std::make_unique<ge::Graph>("eager_attached_stream_graph");
  graph->SetInputs(inputs).SetOutputs(outputs);
  return graph;
}

bool CheckResult(const std::vector<float> &host_x, const std::vector<float> &host_y, const std::vector<float> &host_z,
                 uint32_t round) {
  for (int64_t i = 0; i < kNumElements; ++i) {
    const float expect = host_x[i] + host_y[i];
    if (std::fabs(host_z[i] - expect) > kErrorTolerance) {
      LOG_ERROR("[round ", round, "] mismatch at [", i, "]: got ", host_z[i], " expect ", expect);
      return false;
    }
  }
  LOG_INFO("[round ", round, "] precision check passed (", kNumElements, " elements)");
  return true;
}

/**
 * @brief 在 NPU 上分配 kDataSizeBytes 的设备内存
 */
void *AllocDeviceMemory() {
  void *dev_ptr = nullptr;
  if (aclrtMalloc(&dev_ptr, kDataSizeBytes, ACL_MEM_MALLOC_HUGE_FIRST) != ACL_SUCCESS) {
    return nullptr;
  }
  return dev_ptr;
}

void FreeDeviceMemory(void *ptr) {
  if (ptr != nullptr) {
    aclrtFree(ptr);
  }
}

/**
 * @brief 输入输出缓冲：host 随机数据、设备内存及其 GE Tensor 描述
 */
struct IoBuffers {
  std::vector<float> host_x;
  std::vector<float> host_y;
  void *dev_x{nullptr};
  void *dev_y{nullptr};
  void *dev_z{nullptr};

  void Init() {
    host_x.resize(kNumElements);
    host_y.resize(kNumElements);

    dev_x = AllocDeviceMemory();
    dev_y = AllocDeviceMemory();
    dev_z = AllocDeviceMemory();
  }

  /// 生成一套随机输入并搬到设备，每轮推理前调用以更换输入
  void FillInput(uint32_t seed) {
    std::mt19937 gen(seed);
    std::uniform_real_distribution<float> dist(-1.0f, 1.0f);
    for (int64_t i = 0; i < kNumElements; ++i) {
      host_x[i] = dist(gen);
      host_y[i] = dist(gen);
    }

    aclrtMemcpy(dev_x, kDataSizeBytes, host_x.data(), kDataSizeBytes, ACL_MEMCPY_HOST_TO_DEVICE);
    aclrtMemcpy(dev_y, kDataSizeBytes, host_y.data(), kDataSizeBytes, ACL_MEMCPY_HOST_TO_DEVICE);
  }

  std::vector<gert::Tensor> BuildInputTensors() const {
    std::vector<gert::Tensor> inputs(kNumInputs);
    inputs[0] = {{{kDim}, {kDim}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, dev_x};
    inputs[1] = {{{kDim}, {kDim}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, dev_y};
    return inputs;
  }

  std::vector<gert::Tensor> BuildOutputTensors() const {
    std::vector<gert::Tensor> outputs(1);
    outputs[0] = {{{kDim}, {kDim}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, dev_z};
    return outputs;
  }

  void Cleanup() {
    FreeDeviceMemory(dev_x);
    FreeDeviceMemory(dev_y);
    FreeDeviceMemory(dev_z);
  }
};

/**
 * @brief AddGraph + CompileGraph + LoadGraph（CompileGraph 触发 DeclareResourceUsage，LoadGraph 触发 Execute ->
 * 辅流申请）。编译完成后读取图的流数。
 */
bool SetupGraph(ge::Session &session, const ge::Graph &graph, aclrtStream stream) {
  auto ret = session.AddGraph(kGraphId, graph);
  if (ret != ge::SUCCESS) {
    LOG_ERROR("AddGraph failed");
    return false;
  }

  ret = session.CompileGraph(kGraphId);
  if (ret != ge::SUCCESS) {
    LOG_ERROR("CompileGraph failed");
    return false;
  }

  const auto summary = session.GetCompiledGraphSummary(kGraphId);
  if (summary == nullptr) {
    LOG_ERROR("GetCompiledGraphSummary returned nullptr");
    return false;
  }
  size_t stream_num = 0U;
  ret = summary->GetStreamNum(stream_num);
  if (ret != ge::SUCCESS) {
    LOG_ERROR("GetStreamNum failed, ret=", ret);
    return false;
  }
  // 只打印流数会在申报未生效时假通过，必须与预期值比较。
  LOG_INFO("[StreamNum] GetStreamNum=", stream_num, " expected=", kExpectedStreamNum, " (", kLogicStreamNum,
           " logic streams + ", kReportedAttachedStreamKeys, " reported attached stream key)");
  if (stream_num != kExpectedStreamNum) {
    LOG_ERROR("[StreamNum] expected ", kExpectedStreamNum, ", got ", stream_num);
    return false;
  }

  std::map<ge::AscendString, ge::AscendString> load_options;
  ret = session.LoadGraph(kGraphId, load_options, stream);
  if (ret != ge::SUCCESS) {
    LOG_ERROR("LoadGraph failed");
    return false;
  }
  return true;
}

/**
 * @brief 两轮重放：每轮更换输入后执行，并校验输出精度
 */
bool RunAndCheck(ge::Session &session, aclrtStream stream, IoBuffers &buffers) {
  const auto input_tensors = buffers.BuildInputTensors();
  auto output_tensors = buffers.BuildOutputTensors();
  for (uint32_t iter = 0U; iter < kRunIters; ++iter) {
    const auto round = iter + 1U;
    buffers.FillInput(kRandomSeed + iter);
    const auto ret = session.ExecuteGraphWithStreamAsync(kGraphId, stream, input_tensors, output_tensors);
    if (ret != ge::SUCCESS) {
      LOG_ERROR("[round ", round, "] ExecuteGraphWithStreamAsync failed, ret=", ret);
      return false;
    }
    const auto sync_ret = aclrtSynchronizeStream(stream);
    if (sync_ret != ACL_SUCCESS) {
      LOG_ERROR("[round ", round, "] aclrtSynchronizeStream failed, ret=", sync_ret);
      return false;
    }

    std::vector<float> host_z(kNumElements);
    aclrtMemcpy(host_z.data(), kDataSizeBytes, buffers.dev_z, kDataSizeBytes, ACL_MEMCPY_DEVICE_TO_HOST);
    if (!CheckResult(buffers.host_x, buffers.host_y, host_z, round)) {
      return false;
    }
  }
  return true;
}

// 在线执行（PRIORITY_GRAPH）的 GE 选项，设备由 DEVICE_ID 指定。
std::map<ge::AscendString, ge::AscendString> MakeSessionOptions() {
  const char *device_id_env = std::getenv("DEVICE_ID");
  return std::map<ge::AscendString, ge::AscendString>{
      {"ge.exec.deviceId", device_id_env == nullptr ? "0" : device_id_env},
      {"ge.graphRunMode", "1"},
  };
}
}  // namespace

int main() {
  // 1. GE 初始化（在线执行模式）
  const auto options = MakeSessionOptions();
  const auto init_ret = ge::GEInitialize(options);
  if (init_ret != ge::SUCCESS) {
    LOG_ERROR("GEInitialize failed, ret=", init_ret);
    return 1;
  }

  // 2. 创建执行流（主流，用于 ExecuteGraphWithStreamAsync 调度）
  aclrtStream main_stream = nullptr;
  if (aclrtCreateStream(&main_stream) != ACL_SUCCESS) {
    LOG_ERROR("aclrtCreateStream failed");
    ge::GEFinalize();
    return 1;
  }

  int ret_code = 0;
  IoBuffers buffers;
  {
    ge::Session session(options);
    buffers.Init();
    const auto graph = BuildGraph();
    if (!SetupGraph(session, *graph, main_stream) || !RunAndCheck(session, main_stream, buffers)) {
      ret_code = 1;
    }
    session.RemoveGraph(kGraphId);
  }

  buffers.Cleanup();
  if (!ReleaseAttachedStreamAddEvents()) {
    ret_code = 1;
  }
  if (ret_code == 0) {
    LOG_INFO("========== Eager AttachedStream + ResourceUsage Online E2E: ALL PASS ==========");
  } else {
    LOG_ERROR("========== Eager AttachedStream + ResourceUsage Online E2E: FAILED ==========");
  }

  aclrtDestroyStream(main_stream);
  ge::GEFinalize();
  return ret_code;
}
