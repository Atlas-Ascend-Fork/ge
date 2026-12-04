/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <vector>

#include "ge/ge_api.h"
#include "getting_started_add.h"
#include "ops_proto_legacy.h"
#include "tensor.h"

namespace {
constexpr auto kElements = ge::kGettingStartedAddElements;
constexpr size_t kOutputBytes = kElements * sizeof(float);
constexpr float kTolerance = 1e-6F;

ge::op::Data MakeData(const char *name, int64_t index, const ge::TensorDesc &desc) {
  auto data = ge::op::Data(name).set_attr_index(index);
  data.update_input_desc_x(desc);
  data.update_output_desc_y(desc);
  return data;
}

ge::Graph BuildGraph(const char *name, const ge::TensorDesc &x_desc, const ge::TensorDesc &y_desc) {
  auto x = MakeData("x", 0, x_desc);
  auto y = MakeData("y", 1, y_desc);
  auto add = ge::op::GettingStartedAddCustom("add").set_input_x(x).set_input_y(y);
  ge::Graph graph(name);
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
  return true;
}

bool RunValidCase(ge::Session &session, uint32_t graph_id, const ge::TensorDesc &desc, float sign, const char *label) {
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
  const auto status = session.RunGraph(graph_id, inputs, outputs);
  if (status != ge::SUCCESS) {
    std::cerr << label << ": RunGraph failed, status " << status << std::endl;
    return false;
  }
  if (!CheckOutput(outputs, x, y, label)) {
    return false;
  }
  std::cout << label << ": checked all " << kElements << " output elements" << std::endl;
  return true;
}

bool CheckRejectedGraph(ge::Session &session, uint32_t graph_id, const ge::TensorDesc &x_desc,
                        const ge::TensorDesc &y_desc, const char *label) {
  const auto graph = BuildGraph(label, x_desc, y_desc);
  const auto add_status = session.AddGraph(graph_id, graph);
  if (add_status != ge::SUCCESS) {
    std::cout << label << ": AddGraph rejected input metadata (status " << add_status << ")" << std::endl;
    return true;
  }

  // Compile the invalid graph without executing it, so a rejected case never launches the kernel.
  const auto compile_status = session.CompileGraph(graph_id);
  const auto remove_status = session.RemoveGraph(graph_id);
  if (remove_status != ge::SUCCESS) {
    std::cerr << label << ": RemoveGraph failed, status " << remove_status << std::endl;
    return false;
  }
  if (compile_status == ge::SUCCESS) {
    std::cerr << label << ": CompileGraph unexpectedly accepted invalid input metadata" << std::endl;
    return false;
  }
  std::cout << label << ": CompileGraph rejected input metadata (status " << compile_status << ")" << std::endl;
  return true;
}

bool RunSelfChecks(ge::Session &session) {
  const ge::TensorDesc desc(ge::Shape({kElements}), ge::FORMAT_ND, ge::DT_FLOAT);
  const auto graph = BuildGraph("getting_started_add", desc, desc);
  constexpr uint32_t kGraphId = 0U;
  const auto add_status = session.AddGraph(kGraphId, graph);
  if (add_status != ge::SUCCESS) {
    std::cerr << "AddGraph failed, status " << add_status << std::endl;
    return false;
  }
  // 注意：同一张图不能先 CompileGraph 再 RunGraph（GE API 约束，CompileGraph 需搭配
  // LoadGraph + ExecuteGraphWithStreamAsync）。eager 执行下首次 RunGraph 会触发图构建与推导。
  const bool normal_ok = RunValidCase(session, kGraphId, desc, 1.0F, "first same-graph run") &&
                         RunValidCase(session, kGraphId, desc, -1.0F, "second same-graph run");
  const auto remove_status = session.RemoveGraph(kGraphId);
  if (remove_status != ge::SUCCESS) {
    std::cerr << "RemoveGraph failed, status " << remove_status << std::endl;
    return false;
  }
  if (!normal_ok) {
    return false;
  }

  const ge::TensorDesc wrong_length(ge::Shape({kElements - 1}), ge::FORMAT_ND, ge::DT_FLOAT);
  const ge::TensorDesc wrong_dtype(ge::Shape({kElements}), ge::FORMAT_ND, ge::DT_INT32);
  return CheckRejectedGraph(session, 1U, desc, wrong_length, "reject wrong length") &&
         CheckRejectedGraph(session, 2U, desc, wrong_dtype, "reject wrong dtype");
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
    passed = RunSelfChecks(session);
  }
  const auto finalize_status = ge::GEFinalize();
  if (finalize_status != ge::SUCCESS) {
    std::cerr << "GEFinalize failed, status " << finalize_status << std::endl;
    return 1;
  }
  if (!passed) {
    return 1;
  }
  std::cout << "PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)" << std::endl;
  return 0;
}
