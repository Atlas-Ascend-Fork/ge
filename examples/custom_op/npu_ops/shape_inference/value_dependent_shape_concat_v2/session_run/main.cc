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
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <vector>

#include "ge/ge_api.h"
#include "graph.h"
#include "ops_proto_legacy.h"
#include "tensor.h"
#include "types.h"
#include "concat_v2_custom.h"

using ge::Operator;

namespace {
constexpr uint32_t kGraphId = 0U;
constexpr int64_t kDynamicInputNum = 2;

ge::TensorDesc BuildConcatDimDesc() {
  ge::TensorDesc desc(ge::Shape({1}), ge::FORMAT_ND, ge::DT_INT32);
  desc.SetPlacement(ge::kPlacementHost);
  return desc;
}

ge::op::Data BuildDataOp(const char *name, const ge::TensorDesc &desc) {
  auto data = ge::op::Data(name);
  data.update_input_desc_x(desc);
  data.update_output_desc_y(desc);
  return data;
}

// concat_dim 为 Data 输入（host 放置，与生产算子 GEIR 测试一致）：
// 编译期值不可得保秩退化，运行期由框架物化 host 副本后经执行图 InferShape 节点重推精确 shape
ge::Graph BuildGraph(const ge::TensorDesc &x0_desc, const ge::TensorDesc &x1_desc) {
  auto x0 = BuildDataOp("x0", x0_desc);
  auto x1 = BuildDataOp("x1", x1_desc);
  const auto concat_dim_desc = BuildConcatDimDesc();
  auto concat_dim = BuildDataOp("concat_dim", concat_dim_desc);

  auto concat = ge::op::ConcatV2Custom("concat_v2");
  // 头部插入，保持输入 flat 顺序与 IR 声明顺序一致（默认尾部追加会导致索引错位）
  concat.create_dynamic_input_x(kDynamicInputNum, false);
  concat.update_dynamic_input_desc_x(0, x0_desc);
  concat.update_dynamic_input_desc_x(1, x1_desc);
  concat.update_input_desc_concat_dim(concat_dim_desc);
  concat.set_dynamic_input_x(0, x0);
  concat.set_dynamic_input_x(1, x1);
  concat.set_input_concat_dim(concat_dim);
  concat.set_attr_N(kDynamicInputNum);

  std::vector<Operator> inputs;
  inputs.emplace_back(x0);
  inputs.emplace_back(x1);
  inputs.emplace_back(concat_dim);
  std::vector<Operator> outputs;
  outputs.emplace_back(concat);

  ge::Graph graph("ValueDependentConcatGraph");
  graph.SetInputs(inputs).SetOutputs(outputs);
  return graph;
}

struct ConcatCase {
  const char *name;
  int32_t axis;
  std::vector<int64_t> expected_dims;
  std::vector<float> expected_values;
};

bool RunCase(ge::Session &session, uint32_t graph_id, const ge::Tensor &x0, const ge::Tensor &x1,
             const ConcatCase &test) {
  ge::Tensor concat_dim(BuildConcatDimDesc());
  if (concat_dim.SetData(reinterpret_cast<const uint8_t *>(&test.axis), sizeof(test.axis)) != ge::GRAPH_SUCCESS ||
      concat_dim.GetSize() != sizeof(test.axis)) {
    std::cerr << test.name << ": SetData failed for concat_dim" << std::endl;
    return false;
  }

  std::vector<ge::Tensor> outputs;
  const auto ret = session.RunGraph(graph_id, {x0, x1, concat_dim}, outputs);
  // The out-of-range axis is run after the valid cases on the same graph.
  if (test.expected_dims.empty()) {
    if (ret == ge::SUCCESS) {
      std::cerr << test.name << ": RunGraph accepted an invalid axis " << test.axis << std::endl;
      return false;
    }
    std::cout << test.name << " PASS (expected RunGraph failure, ret: " << ret << ")" << std::endl;
    return true;
  }
  if (ret != ge::SUCCESS || outputs.size() != 1U) {
    std::cerr << test.name << ": expected one output, got " << outputs.size() << ", RunGraph ret: " << ret << std::endl;
    return false;
  }

  const auto &output = outputs.front();
  const auto desc = output.GetTensorDesc();
  const size_t expected_bytes = test.expected_values.size() * sizeof(float);
  const auto *data = output.GetData();
  if (desc.GetShape().GetDims() != test.expected_dims || desc.GetOriginShape().GetDims() != test.expected_dims ||
      desc.GetDataType() != ge::DT_FLOAT || output.GetSize() != expected_bytes || data == nullptr) {
    std::cerr << test.name << ": unexpected output shape, dtype, byte count or data pointer" << std::endl;
    return false;
  }
  // 输出缓冲区按元素类型对齐，按类型视图逐元素读取（避免不安全函数 memcpy）。
  const float *values = reinterpret_cast<const float *>(data);
  for (size_t i = 0U; i < test.expected_values.size(); ++i) {
    const float actual = values[i];
    const float expected = test.expected_values[i];
    if (!std::isfinite(actual) || std::fabs(actual - expected) > 1.0e-6F + 1.0e-6F * std::fabs(expected)) {
      std::cerr << test.name << ": element " << i << ", expected " << expected << ", got " << actual << std::endl;
      return false;
    }
  }
  std::cout << test.name << " PASS" << std::endl;
  return true;
}

bool RunCases(ge::Session &session, uint32_t graph_id, const std::vector<int64_t> &x0_dims,
              const std::vector<float> &x0_values, const std::vector<int64_t> &x1_dims,
              const std::vector<float> &x1_values, const std::vector<ConcatCase> &tests) {
  const ge::TensorDesc x0_desc(ge::Shape(x0_dims), ge::FORMAT_ND, ge::DT_FLOAT);
  const ge::TensorDesc x1_desc(ge::Shape(x1_dims), ge::FORMAT_ND, ge::DT_FLOAT);
  ge::Tensor x0(x0_desc);
  ge::Tensor x1(x1_desc);
  const size_t x0_bytes = x0_values.size() * sizeof(float);
  const size_t x1_bytes = x1_values.size() * sizeof(float);
  if (x0.SetData(reinterpret_cast<const uint8_t *>(x0_values.data()), x0_bytes) != ge::GRAPH_SUCCESS ||
      x1.SetData(reinterpret_cast<const uint8_t *>(x1_values.data()), x1_bytes) != ge::GRAPH_SUCCESS ||
      x0.GetSize() != x0_bytes || x1.GetSize() != x1_bytes) {
    std::cerr << "SetData failed for concat input" << std::endl;
    return false;
  }

  auto graph = BuildGraph(x0_desc, x1_desc);
  const auto ret = session.AddGraph(graph_id, graph);
  if (ret != ge::SUCCESS) {
    std::cerr << "AddGraph failed, ret: " << ret << std::endl;
    return false;
  }
  bool ok = true;
  for (const auto &test : tests) {
    if (!RunCase(session, graph_id, x0, x1, test)) {
      ok = false;
      break;
    }
  }
  (void)session.RemoveGraph(graph_id);
  return ok;
}
}  // namespace

int main(int argc, char *argv[]) {
  (void)argc;
  (void)argv;
  std::map<ge::AscendString, ge::AscendString> options = {
      {"ge.exec.deviceId", "0"},
      // 动态图执行模式（与生产算子 GEIR 测试一致）
      {"ge.graphRunMode", "1"},
  };

  const auto init_ret = ge::GEInitialize(options);
  if (init_ret != ge::SUCCESS) {
    std::cerr << "GEInitialize failed, ret: " << init_ret << std::endl;
    return 1;
  }

  int ret_code = 0;
  {
    ge::Session session(options);

    // Keep the original rank-3 case alongside the rank-2 cases that reuse a graph.
    const bool original_ok =
        RunCases(session, kGraphId, {2, 2, 2}, {1, 2, 3, 4, 5, 6, 7, 8}, {2, 1, 2}, {9, 10, 11, 12},
                 {{"Original rank-3 case", 1, {2, 3, 2}, {1, 2, 3, 4, 9, 10, 5, 6, 7, 8, 11, 12}}});
    const bool reused_ok = RunCases(session, kGraphId + 1U, {2, 2}, {1, 2, 3, 4}, {2, 2}, {5, 6, 7, 8},
                                    {{"V1 axis=0", 0, {4, 2}, {1, 2, 3, 4, 5, 6, 7, 8}},
                                     {"V2 axis=1", 1, {2, 4}, {1, 2, 5, 6, 3, 4, 7, 8}},
                                     {"V3 axis=-1", -1, {2, 4}, {1, 2, 5, 6, 3, 4, 7, 8}},
                                     {"Invalid axis=2", 2, {}, {}}});
    if (!original_ok || !reused_ok) {
      ret_code = 1;
    }
  }

  const auto finalize_ret = ge::GEFinalize();
  if (finalize_ret != ge::SUCCESS) {
    std::cerr << "GEFinalize failed, ret: " << finalize_ret << std::endl;
    return 1;
  }
  return ret_code;
}
