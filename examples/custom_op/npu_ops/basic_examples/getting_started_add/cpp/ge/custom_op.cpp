/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <iostream>
#include "graph/custom_op.h"
#include "getting_started_add.h"

extern "C" void LaunchGettingStartedAdd(const void *x, const void *y, void *z, void *stream);

namespace {
bool IsExpectedShape(const gert::Shape &shape) {
  return (shape.GetDimNum() == 1U) && (shape.GetDim(0) == ge::kGettingStartedAddElements);
}

bool IsExpectedInput(const gert::Tensor *tensor) {
  return (tensor != nullptr) && IsExpectedShape(tensor->GetOriginShape()) &&
         IsExpectedShape(tensor->GetStorageShape()) && (tensor->GetDataType() == ge::DT_FLOAT) &&
         (tensor->GetOriginFormat() == ge::FORMAT_ND) && (tensor->GetStorageFormat() == ge::FORMAT_ND) &&
         (tensor->GetSize() >= ge::kGettingStartedAddElements * sizeof(float)) && (tensor->GetAddr() != nullptr);
}
}  // namespace

namespace ge {
class GettingStartedAddCustom : public ShapeInferOp, public EagerExecuteOp {
 public:
  graphStatus InferShape(gert::InferShapeContext *ctx) override {
    for (size_t i = 0U; i < 2U; ++i) {
      const auto *shape = ctx->GetInputShape(i);
      const auto *desc = ctx->GetInputDesc(i);
      if ((shape == nullptr) || !IsExpectedShape(*shape) || (desc == nullptr) ||
          (desc->GetOriginFormat() != FORMAT_ND) || (desc->GetStorageFormat() != FORMAT_ND)) {
        std::cerr << "[GettingStartedAdd] InferShape expects ND [8192] at input " << i << std::endl;
        return GRAPH_FAILED;
      }
    }
    *ctx->GetOutputShape(0U) = *ctx->GetInputShape(0U);
    return GRAPH_SUCCESS;
  }

  graphStatus InferDataType(gert::InferDataTypeContext *ctx) override {
    if ((ctx->GetInputDataType(0U) != DT_FLOAT) || (ctx->GetInputDataType(1U) != DT_FLOAT)) {
      std::cerr << "[GettingStartedAdd] InferDataType expects float32 inputs" << std::endl;
      return GRAPH_FAILED;
    }
    return ctx->SetOutputDataType(0U, DT_FLOAT);
  }

  graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    const auto *x = ctx->GetInputTensor(0U);
    const auto *y = ctx->GetInputTensor(1U);
    if (!IsExpectedInput(x) || !IsExpectedInput(y)) {
      std::cerr << "[GettingStartedAdd] Execute expects two contiguous float32 ND [8192] inputs" << std::endl;
      return GRAPH_FAILED;
    }
    auto *z = ctx->MallocOutputTensor(0U, x->GetShape(), x->GetFormat(), DT_FLOAT);
    if ((z == nullptr) || (z->GetAddr() == nullptr)) {
      std::cerr << "[GettingStartedAdd] MallocOutputTensor failed" << std::endl;
      return GRAPH_FAILED;
    }
    std::cout << "[GettingStartedAdd] Execute: launch Ascend C Add" << std::endl;
    LaunchGettingStartedAdd(x->GetAddr(), y->GetAddr(), z->GetAddr(), ctx->GetStream());
    return GRAPH_SUCCESS;
  }
};

REG_AUTO_MAPPING_OP(GettingStartedAddCustom);
}  // namespace ge
