/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "exe_graph/runtime/infer_symbol_context.h"
#include "common/checker.h"
#include "graph/symbolizer/symbolic.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"

namespace ge {
namespace {
/**
 * Reshape算子符号化推导，该算子能改变输入数据的形状，根据指定的形状参数对输入的数据进行重排列，输出重新排列后的数据。
 * data：输入数据
 * shape：一个列表，用来定义输出数据的维度，0表示该维度跟输入数据一致，-1表示剩下的数据放入该维度
 * 例如
 * data: {2, 3, 4}
 * shape [1, 0, -1, 2]
 * output:
 * dim1 = 1
 * dim2 = 3
 * dim4 = 2
 * dim3 = (2 * 3 * 4) / (1 * 3 * 2) = 4
 * {1, 3, 4, 2}
 */
graphStatus InferShape4Reshape(gert::InferSymbolContext *context) {
  auto in_shape = context->GetInputSymbolShape(0);
  GE_UNSUPPORTED_IF_NULL(in_shape);
  auto shape_tensor = context->GetInputSymbolTensor(1);
  GE_UNSUPPORTED_IF_NULL(shape_tensor);
  auto out_shape = context->GetOutputSymbolShape(0);
  GE_ASSERT_NOTNULL(out_shape);
  std::vector<Expression> dims;
  const graphStatus ret = InferReshapeDims(*in_shape, *shape_tensor, dims);
  if (ret != GRAPH_SUCCESS) {
    return ret;
  }
  for (const auto &dim : dims) {
    out_shape->AppendDim(dim);
  }
  return GRAPH_SUCCESS;
}

/**
 * AsStrided 的符号 Shape 推导。
 * 【算子功能】根据 size、stride 和 storage_offset 创建输入张量的视图，输出 y 的元素类型与 x 相同。
 * 【算子约束】size、stride 和 storage_offset 是数据依赖输入；size 中每个元素必须是非负 int32 或 int64 常量。
 * 【推导逻辑】读取 size 的符号值，将每个常量值作为输出 Shape 的对应维度；stride 和 storage_offset 不改变输出 Shape。
 * 【举例】x=[N,C,H,W]、size=[N,H,W]、stride=[H*W,W,1]、storage_offset=[0] 时，y=[N,H,W]。
 */
graphStatus InferShape4AsStrided(gert::InferSymbolContext *context) {
  const auto size_tensor = context->GetInputSymbolTensor(1);
  GE_UNSUPPORTED_IF_NULL(size_tensor);
  GE_UNSUPPORTED_IF(!size_tensor->HasValue());
  const auto size_value = SymbolicInferUtil::GetSymbolicValues(*size_tensor);
  const auto out_shape = context->GetOutputSymbolShape(0);
  GE_ASSERT_NOTNULL(out_shape);

  out_shape->Clear();
  for (const auto &dim : size_value) {
    int64_t dim_value = 0;
    if (SymbolicInferUtil::TryGetConstInt(dim, dim_value) != GRAPH_SUCCESS) {
      GELOGW("Symbol Infer unsupported, AsStrided size is not an integer const, node %s[%s].", context->GetNodeName(),
             context->GetNodeType());
      return UNSUPPORTED;
    }
    GE_ASSERT_TRUE(dim_value >= 0, "AsStrided size must be non-negative, actual value[%ld]", dim_value);
    out_shape->AppendDim(Symbol(dim_value));
  }
  return ge::GRAPH_SUCCESS;
}

/**
 * Shape算子的符号化Shape推导
 * 【算子功能】获取输入张量的秩，并将秩表示为一个一维Shape张量的长度。
 * 【算子约束】输入必须存在有效的符号Shape；输出为单个一维张量。
 * 【推导逻辑】读取输入符号Shape的维度数量R，创建一个一维输出符号Shape并将其唯一维度设为R；
 *          该推导只处理Shape，不展开输入Tensor的元素值，输出SymbolicValue由对应符号计算阶段生成。
 * 【举例】输入Shape=[s0,s1,s2]时，输出Shape为[3]。
 */
graphStatus InferShape4Shape(gert::InferSymbolContext *context) {
  const auto in_shape = context->GetInputSymbolShape(0);
  GE_UNSUPPORTED_IF_NULL(in_shape);
  const auto out_shape = context->GetOutputSymbolShape(0);
  GE_ASSERT_NOTNULL(out_shape);

  out_shape->Clear();
  out_shape->AppendDim(Symbol(static_cast<int64_t>(in_shape->GetDimNum())));
  return GRAPH_SUCCESS;
}

IMPL_OP_INFER_SYMBOL_SHAPE_INNER(Shape).InferSymbolShape(InferShape4Shape);
IMPL_OP_INFER_SYMBOL_SHAPE_INNER(Reshape).InferSymbolShape(InferShape4Reshape);
IMPL_OP_INFER_SYMBOL_SHAPE_INNER(AsStrided).InferSymbolShape(InferShape4AsStrided);
}  // namespace
}  // namespace ge
