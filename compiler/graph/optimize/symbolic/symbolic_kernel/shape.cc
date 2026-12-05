/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/checker.h"
#include "graph/symbolizer/symbolic.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"
#include "graph/optimize/symbolic/symbol_compute_context.h"
#include "graph/optimize/symbolic/symbolic_kernel_factory.h"
#include "graph_metadef/common/ge_common/util.h"

namespace ge {
namespace {
constexpr size_t kReshapeInputNum = 2U;
constexpr size_t kReshapeOutputNum = 1U;
constexpr size_t kDataIndex = 0U;
constexpr size_t kShapeIndex = 1U;
constexpr size_t kShapeInputOutputSize = 1U;

}  // namespace

/**
 * Reshape算子的符号化计算
 * 【算子功能】在不改变元素数量和排列顺序的前提下调整输入张量Shape。
 * 【推导逻辑】先读取shape输入的SymbolicValue，逐项解析目标维度：0复制输入对应维度，正数直接作为
 *          输出维度，-1暂存为待推导维度，其他负数拒绝；同时累乘已知输出维度。若存在-1，则用输入
 *          元素总数除以已知输出元素数得到该维度，否则校验输入输出元素总数一致。输出值按元素顺序
 *          直接复用输入SymbolicValue。
 * 【算子约束】shape输入必须有效，最多允许一个-1，且所有显式维度必须为正数或0。
 * 【举例】输入Shape=[2,3,4]、输入value=[x0,x1,...,x23]、shape value=[0,-1]时，输出Shape为[2,12]，
 *          输出value按原元素顺序透传。
 */
graphStatus ReshapeSymbolicKernelCompute(gert::InferSymbolComputeContext *context) {
  GE_ASSERT_NOTNULL(context);
  GE_ASSERT(context->GetComputeNodeInputNum() == kReshapeInputNum, "InputNum=%zu", context->GetComputeNodeInputNum());
  GE_ASSERT(context->GetComputeNodeOutputNum() == kReshapeOutputNum, "OutputNum=%zu",
            context->GetComputeNodeOutputNum());

  const auto input_tensor = context->GetInputSymbolTensor(kDataIndex);
  const auto shape_tensor = context->GetInputSymbolTensor(kShapeIndex);
  GE_UNSUPPORTED_IF_NULL(input_tensor);
  GE_UNSUPPORTED_IF_NULL(shape_tensor);
  std::vector<Expression> output_dims;
  const graphStatus ret = InferReshapeDims(input_tensor->GetOriginSymbolShape(), *shape_tensor, output_dims);
  if (ret != GRAPH_SUCCESS) {
    return ret;
  }

  auto output_tensor = context->GetOutputSymbolTensor(0U);
  GE_ASSERT_NOTNULL(output_tensor);
  SymbolicInferUtil::SetSymbolDims(*output_tensor, output_dims);
  if (input_tensor->HasValue()) {
    SymbolicInferUtil::SetSymbolicValues(*output_tensor, SymbolicInferUtil::GetSymbolicValues(*input_tensor));
  }
  GELOGD("%s[%s] kernel success, %s", context->GetNodeName(), context->GetNodeType(),
         SymbolicInferUtil::DumpSymbolTensor(*output_tensor).c_str());
  return GRAPH_SUCCESS;
}

static graphStatus ShapeSymbolicKernelCompute(gert::InferSymbolComputeContext *context) {
  GE_CHECK_NOTNULL(context);
  GELOGD("Shape Symbolic Kernel in, node %s[%s].", context->GetNodeName(), context->GetNodeType());
  GE_ASSERT(context->GetComputeNodeInputNum() == kShapeInputOutputSize, "InputNum=%zu",
            context->GetComputeNodeInputNum());
  GE_ASSERT(context->GetComputeNodeOutputNum() == kShapeInputOutputSize, "OutputNum=%zu",
            context->GetComputeNodeOutputNum());

  auto input_tensor = context->GetInputSymbolTensor(0U);
  GE_UNSUPPORTED_IF_NULL(input_tensor);
  const auto dims = input_tensor->GetOriginSymbolShape();
  auto symbolic_tensor = context->GetOutputSymbolTensor(0U);
  GE_ASSERT_NOTNULL(symbolic_tensor);
  SymbolicInferUtil::SetSymbolicValues(*symbolic_tensor, SymbolicInferUtil::GetSymbolDims(dims));
  SymbolicInferUtil::SetSymbolDims(*symbolic_tensor, {ge::Symbol(dims.GetDimNum())});

  GELOGD("%s[%s] kernel success, %s", context->GetNodeName(), context->GetNodeType(),
         SymbolicInferUtil::DumpSymbolTensor(*symbolic_tensor).c_str());
  return SUCCESS;
}

REGISTER_SYMBOLIC_KERNEL(Shape, ShapeSymbolicKernelCompute);
REGISTER_SYMBOLIC_KERNEL(Reshape, ReshapeSymbolicKernelCompute);
}  // namespace ge
