/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <algorithm>
#include "common/checker.h"
#include "common/framework_types_internal.h"
#include "exe_graph/runtime/infer_symbol_context.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"
#include "graph/symbolizer/symbolic_utils.h"

namespace ge {
namespace {
constexpr size_t kQueryIndex = 0UL;
constexpr size_t kKeyIndex = 1UL;
constexpr size_t kCosIndex = 2UL;
constexpr size_t kQueryOutputIndex = 0UL;
constexpr size_t kKeyOutputIndex = 1UL;

bool BroadcastDim(const Expression &input_dim, const Expression &other_dim, Expression &output_dim) {
  output_dim = input_dim;
  if (SymbolicUtils::StaticCheckEq(input_dim, other_dim) == TriBool::kTrue ||
      SymbolicUtils::StaticCheckEq(other_dim, kSymbolOne) == TriBool::kTrue ||
      SymbolicUtils::StaticCheckGt(input_dim, other_dim) == TriBool::kTrue) {
    return true;
  }
  if (SymbolicUtils::StaticCheckEq(input_dim, kSymbolOne) == TriBool::kTrue) {
    output_dim = other_dim;
    return true;
  }
  int64_t input_hint = 0;
  int64_t other_hint = 0;
  if (!input_dim.GetHint(input_hint) || !other_dim.GetHint(other_hint)) {
    return false;
  }
  if (input_hint >= other_hint || other_hint == 1) {
    // ApplyRotaryPosEmb supports equal, rotary dim == 1, or partial rotary (input_dim > other_dim).
    return EXPECT_SYMBOL_OR(sym::Ge(input_dim, other_dim), sym::Eq(other_dim, kSymbolOne));
  }
  if (input_hint == 1 && EXPECT_SYMBOL_EQ(input_dim, kSymbolOne)) {
    output_dim = other_dim;
    return true;
  }
  return false;
}

graphStatus BroadcastShape(const gert::SymbolShape &input, const gert::SymbolShape &other, gert::SymbolShape &output) {
  const auto input_rank = input.GetDimNum();
  const auto other_rank = other.GetDimNum();
  const auto max_rank = std::max(input_rank, other_rank);
  output.Clear();
  for (size_t i = 0UL; i < max_rank; ++i) {
    const auto input_dim = i < max_rank - input_rank ? Symbol(1) : input.GetDim(i - (max_rank - input_rank));
    const auto other_dim = i < max_rank - other_rank ? Symbol(1) : other.GetDim(i - (max_rank - other_rank));
    Expression output_dim = input_dim;
    if (!BroadcastDim(input_dim, other_dim, output_dim)) {
      GELOGW("ApplyRotaryPosEmb cannot broadcast input dim %s with rotary dim %s.", input_dim.Str().get(),
             other_dim.Str().get());
      return UNSUPPORTED;
    }
    output.AppendDim(output_dim);
  }
  return GRAPH_SUCCESS;
}
}  // namespace

/**
 * ApplyRotaryPosEmb算子的符号化Shape推导
 * 【算子功能】对query和key应用旋转位置编码，输出query和key的Shape分别与对应输入一致。
 * 【推导逻辑】先读取query、key和cos的符号Shape，按尾部维度对齐，不足的高维补1；逐维按“相等、
 *          rotary维为1、输入维为1、输入维大于rotary维”的顺序判断兼容性，其中最后一种表示cos/sin
 *          只覆盖输入的部分旋转维度。将得到的广播维度依次写入query输出和key输出；在不考虑未知秩的
 *          场景下，sin不参与Shape推导和Shape结果选择。
 * 【算子约束】输入Shape的秩必须已知，支持动态维度和部分旋转位置编码。
 * 【举例】query=[B,Nq,S,8]、key=[B,Nk,S,8]、cos=[1,1,S,4]时，输出分别为
 *          query_out=[B,Nq,S,8]、key_out=[B,Nk,S,8]。
 */
graphStatus ApplyRotaryPosEmbInferSymbolShape(gert::InferSymbolContext *context) {
  GE_ASSERT_NOTNULL(context);
  const auto query = context->GetInputSymbolShape(kQueryIndex);
  const auto key = context->GetInputSymbolShape(kKeyIndex);
  const auto cos = context->GetInputSymbolShape(kCosIndex);
  GE_UNSUPPORTED_IF_NULL(query);
  GE_UNSUPPORTED_IF_NULL(key);
  GE_UNSUPPORTED_IF_NULL(cos);

  auto query_output = context->GetOutputSymbolShape(kQueryOutputIndex);
  auto key_output = context->GetOutputSymbolShape(kKeyOutputIndex);
  GE_ASSERT_NOTNULL(query_output);
  GE_ASSERT_NOTNULL(key_output);

  auto ret = BroadcastShape(*query, *cos, *query_output);
  if (ret != GRAPH_SUCCESS) {
    return ret;
  }
  ret = BroadcastShape(*key, *cos, *key_output);
  if (ret != GRAPH_SUCCESS) {
    return ret;
  }
  return GRAPH_SUCCESS;
}

IMPL_OP_INFER_SYMBOL_SHAPE_INNER(ApplyRotaryPosEmb).InferSymbolShape(ApplyRotaryPosEmbInferSymbolShape);

/**
 * RotaryMul 的符号 Shape 推导。
 * 【算子功能】对 x 应用旋转位置编码：y = x * r1 + rotate_half(x) * r2，其中 r1/r2 为 cos/sin，
 *             沿 x 的前导维度广播，输出 y 与输入 x 同 Shape。
 * 【推导逻辑】透传输入 x 的符号 Shape 到输出 y。
 * 【算子约束】输入 x 的符号 Shape 必须存在。
 * 【举例】x=[B,N,S,D]、r1=r2=[B,N,1,D] 时，y=[B,N,S,D]。
 */
graphStatus InferShape4RotaryMul(gert::InferSymbolContext *context) {
  const auto x_shape = context->GetInputSymbolShape(0U);
  GE_UNSUPPORTED_IF_NULL(x_shape);
  auto y_shape = context->GetOutputSymbolShape(0U);
  GE_ASSERT_NOTNULL(y_shape);
  *y_shape = *x_shape;
  return GRAPH_SUCCESS;
}
IMPL_OP_INFER_SYMBOL_SHAPE_INNER(RotaryMul).InferSymbolShape(InferShape4RotaryMul);

namespace {
/**
 * RotaryPositionEmbeddingGrad 的符号 Shape 推导。
 * 【算子功能】RotaryPositionEmbedding 的梯度：输入 dy/cos/sin（x 为可选中间量），输出 dx/dcos/dsin。
 * 【推导逻辑】三个输出分别透传 dy、cos、sin 的符号 Shape。
 * 【举例】dy=[B,S,H]、cos=[B,S,H]、sin=[B,S,H] 时，dx=dcos=dsin=[B,S,H]。
 */
graphStatus InferShape4RotaryPositionEmbeddingGrad(gert::InferSymbolContext *context) {
  constexpr size_t kDyIdx = 0UL;
  constexpr size_t kCosIdx = 1UL;
  constexpr size_t kSinIdx = 2UL;
  const auto dy_shape = context->GetInputSymbolShape(kDyIdx);
  GE_UNSUPPORTED_IF_NULL(dy_shape);
  const auto cos_shape = context->GetInputSymbolShape(kCosIdx);
  GE_UNSUPPORTED_IF_NULL(cos_shape);
  const auto sin_shape = context->GetInputSymbolShape(kSinIdx);
  GE_UNSUPPORTED_IF_NULL(sin_shape);
  const auto dx_shape = context->GetOutputSymbolShape(0);
  GE_ASSERT_NOTNULL(dx_shape);
  const auto dcos_shape = context->GetOutputSymbolShape(1);
  GE_ASSERT_NOTNULL(dcos_shape);
  const auto dsin_shape = context->GetOutputSymbolShape(2);
  GE_ASSERT_NOTNULL(dsin_shape);
  *dx_shape = *dy_shape;
  *dcos_shape = *cos_shape;
  *dsin_shape = *sin_shape;
  return GRAPH_SUCCESS;
}
}  // namespace

IMPL_OP_INFER_SYMBOL_SHAPE_INNER(RotaryPositionEmbeddingGrad).InferSymbolShape(InferShape4RotaryPositionEmbeddingGrad);
}  // namespace ge
