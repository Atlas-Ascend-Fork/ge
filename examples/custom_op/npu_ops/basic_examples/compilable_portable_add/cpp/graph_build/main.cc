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
#include <iostream>
#include "add_custom.h"
#include "graph.h"
#include "ops_proto_legacy.h"
#include "tensor.h"
#include "types.h"

namespace {
constexpr int64_t kElements = 8192;

ge::op::Data MakeData(const char *name, int64_t index, const ge::TensorDesc &desc) {
  auto data = ge::op::Data(name).set_attr_index(index);
  data.update_input_desc_x(desc);
  data.update_output_desc_y(desc);
  return data;
}
}  // namespace

int main() {
  const ge::TensorDesc desc(ge::Shape({kElements}), ge::FORMAT_ND, ge::DT_FLOAT);
  auto x = MakeData("x", 0, desc);
  auto y = MakeData("y", 1, desc);
  auto add = ge::op::AddCustom("add").set_input_x1(x).set_input_x2(y);
  ge::Graph graph("compilable_add_offline");
  graph.SetInputs({x, y}).SetOutputs({add});

  const auto status = graph.SaveToFile("./single_add.air");
  if (status != ge::GRAPH_SUCCESS) {
    std::cerr << "SaveToFile failed, status " << status << std::endl;
    return 1;
  }
  std::cout << "Exported single_add.air" << std::endl;
  return 0;
}
