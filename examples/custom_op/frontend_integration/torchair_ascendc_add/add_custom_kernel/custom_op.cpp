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

#include "acl/acl_rt.h"
#include "add_custom_kernel.h"
#include "graph/custom_op.h"
#include "register/op_def_registry.h"
#include "register/op_impl_registry.h"

using namespace ge;

namespace {
bool IsAddShape(const gert::Shape &shape) {
  return shape.GetDimNum() == 2U && shape.GetDim(0U) == kAddRows && shape.GetDim(1U) == kAddColumns;
}

bool IsAddInput(const gert::Tensor *input) {
  return input != nullptr && IsAddShape(input->GetOriginShape()) && IsAddShape(input->GetStorageShape()) &&
         input->GetDataType() == DT_FLOAT16 && input->GetOriginFormat() == FORMAT_ND &&
         input->GetStorageFormat() == FORMAT_ND && input->GetSize() >= kAddElements * sizeof(uint16_t) &&
         input->GetAddr() != nullptr;
}
}  // namespace

class AddCustom : public EagerExecuteOp {
 public:
  graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    const auto *x = ctx->GetInputTensor(0U);
    const auto *y = ctx->GetInputTensor(1U);
    if (!IsAddInput(x) || !IsAddInput(y)) {
      std::cerr << "AddCustom expects two contiguous float16 ND [8, 2048] inputs" << std::endl;
      return GRAPH_FAILED;
    }
    auto *z = ctx->MallocOutputTensor(0U, x->GetShape(), x->GetFormat(), DT_FLOAT16);
    if (z == nullptr || z->GetAddr() == nullptr) {
      std::cerr << "AddCustom failed to allocate the output tensor" << std::endl;
      return GRAPH_FAILED;
    }
    launch_add_custom(static_cast<uint8_t *>(const_cast<void *>(x->GetAddr())),
                      static_cast<uint8_t *>(const_cast<void *>(y->GetAddr())), static_cast<uint8_t *>(z->GetAddr()),
                      ctx->GetStream());
    return GRAPH_SUCCESS;
  }
};

REG_OP(AddCustom)
    .INPUT(x, TensorType({DT_FLOAT16}))
    .INPUT(y, TensorType({DT_FLOAT16}))
    .OUTPUT(z, TensorType({DT_FLOAT16}))
    .OP_END_FACTORY_REG(AddCustom);

graphStatus InferShapeForAdd(gert::InferShapeContext *context) {
  const auto *x = context->GetInputShape(0U);
  const auto *y = context->GetInputShape(1U);
  if (x == nullptr || y == nullptr || !IsAddShape(*x) || !IsAddShape(*y)) {
    std::cerr << "AddCustom expects both input shapes to be [8, 2048]" << std::endl;
    return GRAPH_FAILED;
  }
  *context->GetOutputShape(0U) = *x;
  return GRAPH_SUCCESS;
}

IMPL_OP(AddCustom).InferShape(InferShapeForAdd);
REG_AUTO_MAPPING_OP(AddCustom);
