/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>

#include "parser/onnx/onnx_parser_internal.h"
#include "proto/onnx/ge_onnx.pb.h"

namespace ge {
// 模型没有根图时，SetExternalPath 只能经 mutable_graph() 取可变图，对缺省字段调用它会在 protobuf 里
// 凭空补出一张空图并置上存在位，使 ModelParseToGraph 的 E16004 校验对文件路径失效。用例独立成文件，
// 不再撑大 onnx_parser_unittest.cc。
TEST(UtestOnnxExternalData, SetExternalPathWithoutGraph) {
  OnnxModelParser model_parser;
  ge::onnx::ModelProto model_proto;
  ASSERT_FALSE(model_proto.has_graph());

  EXPECT_EQ(model_parser.SetExternalPath("/usr/local", model_proto), SUCCESS);
  EXPECT_FALSE(model_proto.has_graph());
}
}  // namespace ge
