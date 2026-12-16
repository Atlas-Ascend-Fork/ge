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
#include "common/framework_types_internal.h"
#include "exe_graph/runtime/infer_symbol_context.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"

namespace ge {
namespace {
constexpr size_t kValueIdx = 2U;
constexpr size_t kInitialStateIdx = 4U;
constexpr size_t kOutIdx = 0U;
constexpr size_t kFinalStateIdx = 1U;

/**
 * ChunkGatedDeltaRule 的符号 Shape 推导。
 * 【算子功能】分块计算带门控的 Delta Rule 线性注意力，输出 out 与输入 value 同 Shape，
 *             输出 final_state 与输入 initial_state 同 Shape。
 * 【推导逻辑】分别透传 value 和 initial_state 的符号 Shape 到 out 和 final_state。
 * 【算子约束】value、initial_state 的符号 Shape 必须存在。
 * 【举例】value=[B,T,H*V]、initial_state=[B,H,K,V] 时，out=[B,T,H*V]、final_state=[B,H,K,V]。
 */
graphStatus InferShape4ChunkGatedDeltaRule(gert::InferSymbolContext *context) {
  const auto value_shape = context->GetInputSymbolShape(kValueIdx);
  GE_UNSUPPORTED_IF_NULL(value_shape);
  const auto initial_state_shape = context->GetInputSymbolShape(kInitialStateIdx);
  GE_UNSUPPORTED_IF_NULL(initial_state_shape);
  auto out_shape = context->GetOutputSymbolShape(kOutIdx);
  GE_ASSERT_NOTNULL(out_shape);
  auto final_state_shape = context->GetOutputSymbolShape(kFinalStateIdx);
  GE_ASSERT_NOTNULL(final_state_shape);

  *out_shape = *value_shape;
  *final_state_shape = *initial_state_shape;
  return GRAPH_SUCCESS;
}
IMPL_OP_INFER_SYMBOL_SHAPE_INNER(ChunkGatedDeltaRule).InferSymbolShape(InferShape4ChunkGatedDeltaRule);
}  // namespace
}  // namespace ge
