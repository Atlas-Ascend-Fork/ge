/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// GE Session 原生驱动：不依赖 TensorFlow，直接构图 Data + Data -> AddCustom 并执行，
// 验证 Triton 编译出的 add_kernel.npubin 可由 GE 自定义算子交付件（libcust_opapi.so）独立下发。
// 同一张图连续运行两组数据，逐元素比较全部 8192 个输出；会话销毁后调用交付件导出的
// ReleaseTritonAddKernelBinary 卸载 npubin 二进制（驱动因此直接链接 libcust_opapi.so）。

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <vector>

#include "add_custom.h"
#include "ge/ge_api.h"
#include "graph.h"
#include "ops_proto_legacy.h"
#include "tensor.h"
#include "types.h"

namespace {
constexpr int64_t kElements = 8192;
constexpr size_t kOutputBytes = kElements * sizeof(float);
constexpr float kTolerance = 1e-6F;
constexpr uint32_t kGraphId = 0U;

// 由 libcust_opapi.so 导出：卸载 Execute 中缓存的 npubin 二进制。
extern "C" bool ReleaseTritonAddKernelBinary();

ge::op::Data MakeData(const char *name, int64_t index, const ge::TensorDesc &desc) {
  auto data = ge::op::Data(name).set_attr_index(index);
  data.update_input_desc_x(desc);
  data.update_output_desc_y(desc);
  return data;
}

ge::Graph BuildGraph(const ge::TensorDesc &desc) {
  auto x = MakeData("x", 0, desc);
  auto y = MakeData("y", 1, desc);
  auto add = ge::op::AddCustom("add").set_input_x(x).set_input_y(y);
  ge::Graph graph("triton_add_session");
  graph.SetInputs({x, y}).SetOutputs({add});
  return graph;
}

bool CheckOutput(const std::vector<ge::Tensor> &outputs, const std::vector<float> &x, const std::vector<float> &y,
                 const char *label) {
  if (outputs.size() != 1U) {
    std::cerr << label << ": expected one output, got " << outputs.size() << std::endl;
    return false;
  }
  const auto &output = outputs.front();
  const auto *data = output.GetData();
  const auto desc = output.GetTensorDesc();
  const auto dims = desc.GetShape().GetDims();
  if ((dims.size() != 1U) || (dims.front() != kElements) || (desc.GetDataType() != ge::DT_FLOAT) ||
      (desc.GetFormat() != ge::FORMAT_ND) || (output.GetSize() != kOutputBytes) || (data == nullptr)) {
    std::cerr << label << ": expected a float32 ND [8192] output with " << kOutputBytes << " bytes"
              << ", got rank " << dims.size() << ", first dimension " << (dims.empty() ? -1 : dims.front())
              << ", dtype " << desc.GetDataType() << ", format " << desc.GetFormat() << ", " << output.GetSize()
              << " bytes" << std::endl;
    return false;
  }
  // 输出缓冲区按元素类型对齐，按类型视图逐元素读取（避免不安全函数 memcpy）。
  const float *values = reinterpret_cast<const float *>(data);
  for (size_t i = 0U; i < x.size(); ++i) {
    const float actual = values[i];
    const float expected = x[i] + y[i];
    if (!std::isfinite(actual) || (std::abs(actual - expected) > kTolerance * (1.0F + std::abs(expected)))) {
      std::cerr << label << ": output[" << i << "] expected " << expected << ", got " << actual << std::endl;
      return false;
    }
  }
  std::cout << label << ": checked all " << kElements << " output elements against host reference" << std::endl;
  return true;
}

bool RunValidCase(ge::Session &session, const ge::TensorDesc &desc, float sign, const char *label) {
  std::vector<float> x(kElements);
  std::vector<float> y(kElements);
  for (size_t i = 0U; i < x.size(); ++i) {
    x[i] = sign * static_cast<float>(i % 17U);
    y[i] = static_cast<float>(i % 7U);
  }

  std::vector<ge::Tensor> inputs{ge::Tensor(desc), ge::Tensor(desc)};
  if ((inputs[0].SetData(reinterpret_cast<const uint8_t *>(x.data()), kOutputBytes) != ge::GRAPH_SUCCESS) ||
      (inputs[1].SetData(reinterpret_cast<const uint8_t *>(y.data()), kOutputBytes) != ge::GRAPH_SUCCESS)) {
    std::cerr << label << ": SetData failed" << std::endl;
    return false;
  }
  std::vector<ge::Tensor> outputs;
  const auto status = session.RunGraph(kGraphId, inputs, outputs);
  if (status != ge::SUCCESS) {
    std::cerr << label << ": RunGraph failed, status " << status << std::endl;
    return false;
  }
  return CheckOutput(outputs, x, y, label);
}
}  // namespace

int main() {
  const char *device_id = std::getenv("DEVICE_ID");
  const std::map<ge::AscendString, ge::AscendString> options = {
      {"ge.exec.deviceId", device_id == nullptr ? "0" : device_id},
      {"ge.graphRunMode", "1"},
  };
  const auto init_status = ge::GEInitialize(options);
  if (init_status != ge::SUCCESS) {
    std::cerr << "GEInitialize failed, status " << init_status << std::endl;
    return 1;
  }

  bool passed = false;
  {
    ge::Session session(options);
    const ge::TensorDesc desc(ge::Shape({kElements}), ge::FORMAT_ND, ge::DT_FLOAT);
    auto graph = BuildGraph(desc);
    const auto add_status = session.AddGraph(kGraphId, graph);
    if (add_status != ge::SUCCESS) {
      std::cerr << "AddGraph failed, status " << add_status << std::endl;
    } else {
      passed = RunValidCase(session, desc, 1.0F, "first run") && RunValidCase(session, desc, -1.0F, "second run");
      const auto remove_status = session.RemoveGraph(kGraphId);
      if (remove_status != ge::SUCCESS) {
        std::cerr << "RemoveGraph failed, status " << remove_status << std::endl;
        passed = false;
      }
    }
  }
  // 图已卸载、会话已销毁，不再有引用 npubin 的模型或任务，此时才卸载二进制；须在 GEFinalize 前完成。
  if (!ReleaseTritonAddKernelBinary()) {
    std::cerr << "ReleaseTritonAddKernelBinary failed" << std::endl;
    passed = false;
  }
  const auto finalize_status = ge::GEFinalize();
  if (finalize_status != ge::SUCCESS) {
    std::cerr << "GEFinalize failed, status " << finalize_status << std::endl;
    return 1;
  }
  if (!passed) {
    return 1;
  }
  std::cout << "PASS: 2 cases (first run, second run)" << std::endl;
  return 0;
}
