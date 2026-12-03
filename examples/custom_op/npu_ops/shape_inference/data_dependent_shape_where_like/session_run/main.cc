/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <memory>
#include <vector>

#include "ge/ge_api.h"
#include "graph.h"
#include "ops_proto_legacy.h"
#include "tensor.h"
#include "types.h"
#include "where_like_custom.h"

using ge::Operator;

namespace {
constexpr uint32_t kGraphId = 0U;

std::unique_ptr<ge::Graph> BuildGraph() {
  ge::TensorDesc input_desc(ge::Shape({8}), ge::FORMAT_ND, ge::DT_BOOL);
  auto data = ge::op::Data("data");
  data.update_input_desc_x(input_desc);
  data.update_output_desc_y(input_desc);

  auto where = ge::op::WhereLikeCustom("where_like").set_input_x(data);

  std::vector<Operator> inputs;
  inputs.emplace_back(data);
  std::vector<Operator> outputs;
  outputs.emplace_back(where);

  auto graph = std::make_unique<ge::Graph>("ThirdClassWhereGraph");
  graph->SetInputs(inputs).SetOutputs(outputs);
  return graph;
}

bool RunCase(ge::Session &session, const char *name, const std::vector<uint8_t> &mask,
             const std::vector<int64_t> &expected) {
  ge::Tensor input(ge::TensorDesc(ge::Shape({8}), ge::FORMAT_ND, ge::DT_BOOL));
  if (input.SetData(mask.data(), mask.size()) != ge::GRAPH_SUCCESS || input.GetSize() != mask.size()) {
    std::cerr << name << ": SetData failed" << std::endl;
    return false;
  }

  std::vector<ge::Tensor> outputs;
  const auto ret = session.RunGraph(kGraphId, {input}, outputs);
  if (ret != ge::SUCCESS || outputs.size() != 1U) {
    std::cerr << name << ": expected one output, got " << outputs.size() << ", RunGraph ret: " << ret << std::endl;
    return false;
  }

  const auto &output = outputs.front();
  const auto desc = output.GetTensorDesc();
  const std::vector<int64_t> expected_dims = {static_cast<int64_t>(expected.size()), 1};
  const size_t expected_bytes = expected.size() * sizeof(int64_t);
  if (desc.GetShape().GetDims() != expected_dims || desc.GetOriginShape().GetDims() != expected_dims ||
      desc.GetDataType() != ge::DT_INT64 || output.GetSize() != expected_bytes) {
    std::cerr << name << ": unexpected output shape, dtype or byte count. Expected [" << expected.size()
              << ", 1], INT64 and " << expected_bytes << " bytes, got " << output.GetSize() << " bytes" << std::endl;
    return false;
  }

  // A zero-length output has no values to read, even if the operator allocated an upper-bound buffer.
  const auto *data = output.GetData();
  if (!expected.empty() && data == nullptr) {
    std::cerr << name << ": missing output data" << std::endl;
    return false;
  }
  // 输出缓冲区按元素类型对齐，按类型视图逐元素读取（避免不安全函数 memcpy）。
  const int64_t *values = reinterpret_cast<const int64_t *>(data);
  for (size_t i = 0U; i < expected.size(); ++i) {
    const int64_t actual = values[i];
    if (actual != expected[i]) {
      std::cerr << name << ": element " << i << ", expected " << expected[i] << ", got " << actual << std::endl;
      return false;
    }
  }
  // 把实际 shape 与逻辑字节数写进日志：D2（全零输入）由此单独记录是否回写为 [0,1] 和 0 字节。
  const auto actual_dims = desc.GetShape().GetDims();
  std::cout << name << " PASS: output shape [";
  for (size_t i = 0U; i < actual_dims.size(); ++i) {
    if (i != 0U) {
      std::cout << ", ";
    }
    std::cout << actual_dims[i];
  }
  std::cout << "], logical bytes " << output.GetSize() << std::endl;
  return true;
}
}  // namespace

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;
  std::map<ge::AscendString, ge::AscendString> options = {
      {"ge.exec.deviceId", "0"},
      {"ge.graphRunMode", "0"},
  };

  const auto init_ret = ge::GEInitialize(options);
  if (init_ret != ge::SUCCESS) {
    std::cerr << "GEInitialize failed, ret: " << init_ret << std::endl;
    return 1;
  }

  int ret_code = 0;
  {
    ge::Session session(options);
    auto graph = BuildGraph();
    if (graph == nullptr) {
      std::cerr << "BuildGraph failed" << std::endl;
      (void)ge::GEFinalize();
      return 1;
    }
    const auto add_graph_ret = session.AddGraph(kGraphId, *graph);
    if (add_graph_ret != ge::SUCCESS) {
      std::cerr << "AddGraph failed, ret: " << add_graph_ret << std::endl;
      ret_code = 1;
    } else {
      if (!RunCase(session, "D1 partial matches", {1, 0, 1, 0, 1, 0, 0, 1}, {0, 2, 4, 7}) ||
          !RunCase(session, "D2 no matches", {0, 0, 0, 0, 0, 0, 0, 0}, {}) ||
          !RunCase(session, "D3 all matches", {1, 1, 1, 1, 1, 1, 1, 1}, {0, 1, 2, 3, 4, 5, 6, 7})) {
        ret_code = 1;
      }
      (void)session.RemoveGraph(kGraphId);
    }
  }

  const auto finalize_ret = ge::GEFinalize();
  if (finalize_ret != ge::SUCCESS) {
    std::cerr << "GEFinalize failed, ret: " << finalize_ret << std::endl;
    return 1;
  }
  return ret_code;
}
