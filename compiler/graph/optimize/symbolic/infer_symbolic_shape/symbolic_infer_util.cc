/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "symbolic_infer_util.h"

#include <algorithm>
#include <vector>
#include "graph/symbolizer/symbolic.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/type_utils.h"
#include "graph/debug/ge_attr_define.h"
#include "base/registry/op_impl_space_registry_v2.h"
#include "graph/optimize/symbolic/symbolic_kernel_factory.h"

#include <op_type_utils.h>

namespace ge {
constexpr static size_t kByteBitCount = 8UL;

namespace {
constexpr const char *const kNeedSymbolizeValueIdxsAttr = "_ge_need_symbolize_value_idxs";

// 值符号计算仅支持整型dtype
bool IsIntegerDtype(const DataType dtype) {
  return dtype == DT_INT32 || dtype == DT_INT64 || dtype == DT_UINT32 || dtype == DT_UINT64;
}

// 尺寸准入：Data节点静态shape可得且元素数超限(或维乘积溢出)返回false；
// 静态shape未知时放行，由符号化按真实tensor兜底
bool IsWithinSymbolizeSizeLimit(const Node *data_node) {
  if (data_node == nullptr) {
    return false;
  }
  const auto &op_desc = data_node->GetOpDesc();
  if (op_desc == nullptr) {
    return false;
  }
  const auto &shape = op_desc->GetOutputDesc(0U).GetShape();
  if (shape.IsUnknownShape() || shape.IsUnknownDimNum()) {
    return true;
  }
  // GetShapeSize 在维乘积溢出时返回 -1，一并拦截
  const int64_t shape_size = shape.GetShapeSize();
  return (shape_size >= 0) && (shape_size <= kMaxSymbolizeValueElemNum);
}

// 间接(前向)值依赖的data准入：整型且shape全静态；元素数上限由 IsWithinSymbolizeSizeLimit 统一把关
bool IsValueRelayEligibleDataNode(const Node *data_node) {
  const auto &op_desc = data_node->GetOpDesc();
  if (op_desc == nullptr) {
    return false;
  }
  const auto &output_desc = op_desc->GetOutputDesc(0U);
  if (!IsIntegerDtype(output_desc.GetDataType())) {
    GELOGI("data node %s is not value relay eligible, dtype %s is not integer.", data_node->GetNamePtr(),
           TypeUtils::DataTypeToSerialString(output_desc.GetDataType()).c_str());
    return false;
  }
  const auto &shape = output_desc.GetShape();
  if (shape.IsUnknownShape() || shape.IsUnknownDimNum()) {
    GELOGI("data node %s is not value relay eligible, shape is unknown.", data_node->GetNamePtr());
    return false;
  }
  return true;
}

// 遍历data节点的消费者边，提取两类信号：声明制值依赖、消费者是否注册值符号计算kernel
graphStatus InspectDataConsumers(const Node *data_node, bool &declared, bool &has_value_kernel) {
  declared = false;
  has_value_kernel = false;
  for (const auto *out_anchor : data_node->GetAllOutDataAnchorsPtr()) {
    GE_ASSERT_NOTNULL(out_anchor);
    for (const auto *peer_anchor : out_anchor->GetPeerInDataAnchorsPtr()) {
      GE_ASSERT_NOTNULL(peer_anchor);
      auto *owner_node = peer_anchor->GetOwnerNodeBarePtr();
      GE_ASSERT_NOTNULL(owner_node);
      const auto &consumer_op = owner_node->GetOpDesc();
      GE_ASSERT_NOTNULL(consumer_op);
      const size_t input_idx = static_cast<size_t>(peer_anchor->GetIdx());
      if (SymbolicInferUtil::IsInputValueDependent(consumer_op, input_idx)) {
        GELOGI("data node %s is value-dependent, consumer %s input idx %zu is data dependency or in op_infer_depends.",
               data_node->GetNamePtr(), consumer_op->GetNamePtr(), input_idx);
        declared = true;
        return GRAPH_SUCCESS;
      }
      if (SymbolicKernelFactory::GetInstance().Create(consumer_op->GetType()) != nullptr) {
        has_value_kernel = true;
      }
    }
  }
  return GRAPH_SUCCESS;
}
}  // namespace

bool SymbolicInferUtil::NeedSymbolizeValueDataNode(const Node *data_node) {
  if (data_node == nullptr) {
    return false;
  }
  if (!IsWithinSymbolizeSizeLimit(data_node)) {
    const auto &op_desc = data_node->GetOpDesc();
    // op_desc 为空或维乘积溢出时 GetShapeSize 均为非法值(-1)：两者都不是"超限"，需要单独区分
    const int64_t shape_size = op_desc == nullptr ? -1L : op_desc->GetOutputDesc(0U).GetShape().GetShapeSize();
    if (shape_size < 0) {
      GELOGI("data node %s has no valid output shape size (no op desc or dim product overflow), skip.",
             data_node->GetNamePtr());
    } else {
      GELOGI("data node %s symbolize value size %ld exceeds limit %ld, skip.", data_node->GetNamePtr(), shape_size,
             kMaxSymbolizeValueElemNum);
    }
    return false;
  }
  bool declared = false;
  bool has_value_kernel = false;
  if (InspectDataConsumers(data_node, declared, has_value_kernel) != GRAPH_SUCCESS) {
    return false;
  }
  // 直连声明值依赖 ‖ 间接值依赖(消费者注册了值符号计算kernel且data可符号化)
  return declared || (has_value_kernel && IsValueRelayEligibleDataNode(data_node));
}

graphStatus SymbolicInferUtil::TryGetConstInt(const Expression &expr, int64_t &value) {
  if (expr.GetExprType() != ExprType::kExprConstantInteger) {
    return UNSUPPORTED;
  }
  return expr.GetConstValue(value) ? GRAPH_SUCCESS : UNSUPPORTED;
}

Status SymbolicInferUtil::Broadcast(const std::vector<std::vector<Expression>> &shapes,
                                    std::vector<Expression> &b_shape) {
  if (shapes.empty()) {
    b_shape.clear();
    return SUCCESS;
  }
  // 1. 挑选rank最大值
  size_t max_rank = 0;
  for (const auto &shape : shapes) {
    max_rank = std::max(max_rank, shape.size());
  }
  // 2. 初始化输出结果和广播标志
  b_shape.clear();
  // 3. 右对齐方式计算broadcast，比如[4, 2, 3]和[2, 3]，输出为[4, 2, 3]
  for (size_t dim = 0U; dim < max_rank; ++dim) {
    bool found = false;
    for (const auto &shape : shapes) {
      int32_t true_idx = dim + shape.size() - max_rank;
      if (true_idx >= 0) {
        const Expression &s = shape[true_idx];
        if (!found) {
          b_shape.emplace_back(s);
          found = true;
          continue;
        }
        if (EXPECT_SYMBOL_EQ(b_shape[dim], s)) {
          if (s.IsConstExpr()) {
            b_shape[dim] = s;
          }
          GELOGI("Symbol input0[%zu]:%s is equal to input1[%zu]:%s, no need broadcast.", true_idx,
                 b_shape[dim].Str().get(), true_idx, s.Str().get());
        } else if (EXPECT_SYMBOL_EQ(s, Symbol(1))) {
          GELOGI("Symbol input1[%zu]:%s is equal to symbol(1), should broadcast to input0[%zu]:%s.", true_idx,
                 s.Str().get(), true_idx, b_shape[dim].Str().get());
        } else if (EXPECT_SYMBOL_EQ(b_shape[dim], Symbol(1))) {
          GELOGI("Symbol input0[%zu]:%s is equal to symbol(1), should broadcast to input1[%zu]:%s.", true_idx,
                 b_shape[dim].Str().get(), true_idx, s.Str().get());
          b_shape[dim] = s;
        } else {
          GELOGE(ge::FAILED, "Symbol input0[%zu]:%s is not equal to input1[%zu]:%s which cannot broadcast.", true_idx,
                 b_shape[dim].Str().get(), true_idx, s.Str().get());
          return FAILED;
        }
      }
    }
  }
  return SUCCESS;
}

std::string SymbolicInferUtil::DumpSymbolTensor(const gert::SymbolTensor &symbolic_tensor) {
  std::string debug_msg = "origin symbol shape: ";
  debug_msg += SymbolicInferUtil::VectorExpressionToStr(
      SymbolicInferUtil::GetSymbolDims(symbolic_tensor.GetOriginSymbolShape()));
  debug_msg += ", symbolic value: ";
  if (symbolic_tensor.HasValue()) {
    debug_msg += SymbolicInferUtil::VectorExpressionToStr(SymbolicInferUtil::GetSymbolicValues(symbolic_tensor));
  } else {
    debug_msg += "None";
  }
  return debug_msg;
}

bool SymbolicInferUtil::IsSupportCondNode(const ge::NodePtr &node) {
  GE_WARN_ASSERT(node != nullptr);
  std::string node_type = node->GetType();
  return (kIfOpTypes.find(node_type) != kIfOpTypes.end()) || (kCaseOpTypes.find(node_type) != kCaseOpTypes.end());
}

NodePtr SymbolicInferUtil::GetCondInput(const NodePtr &node) {
  GE_WARN_ASSERT(IsSupportCondNode(node));
  auto cond_input = NodeUtils::GetInDataNodeByIndex(*node, 0);
  GE_WARN_ASSERT(cond_input != nullptr);
  GELOGD("Get cond node[%s] input[%s] success.", node->GetNamePtr(), cond_input->GetNamePtr());
  // 如果node节点的输入时cast，size，stringlength需要再往上找
  const std::set<string> vaild_types = {"Cast", "Size", "StringLength"};
  if (vaild_types.find(cond_input->GetType()) != vaild_types.end()) {
    cond_input = NodeUtils::GetInDataNodeByIndex(*cond_input, 0);
    GE_ASSERT_NOTNULL(cond_input);
    GELOGD("Cond node[%s] input is cast/size/stringlength, get input[%s] success.", node->GetNamePtr(),
           cond_input->GetNamePtr());
  }
  // 如果不是data节点, 直接返回
  if (!OpTypeUtils::IsDataNode(cond_input->GetType())) {
    return cond_input;
  }
  // 如果是data节点找根图的节点
  auto parent_input = NodeUtils::GetParentInput(*cond_input);
  return parent_input == nullptr ? cond_input : parent_input;
}

bool SymbolicInferUtil::IsInputValueDependent(const OpDescPtr &op_desc, size_t instance_index) {
  if (op_desc == nullptr) {
    return false;
  }
  const auto space_registry = gert::DefaultOpImplSpaceRegistryV2::GetInstance().GetSpaceRegistry();
  const auto *funcs = space_registry == nullptr ? nullptr : space_registry->GetOpImpl(op_desc->GetType().c_str());
  if ((funcs != nullptr) && !ge::OpDescUtils::GetInputIrIndexes2InstanceIndexesPairMap(op_desc).empty()) {
    size_t ir_index;
    if ((ge::OpDescUtils::GetInputIrIndexByInstanceIndex(op_desc, instance_index, ir_index) == GRAPH_SUCCESS) &&
        funcs->IsInputDataDependency(ir_index)) {
      return true;
    }
  }
  const auto &op_infer_depends = op_desc->GetOpInferDepends();
  if (!op_infer_depends.empty()) {
    const auto input_name = op_desc->GetValidInputNameByIndex(static_cast<uint32_t>(instance_index));
    if (std::find(op_infer_depends.cbegin(), op_infer_depends.cend(), input_name) != op_infer_depends.cend()) {
      return true;
    }
  }
  return false;
}

Status SymbolicInferUtil::GetNeedSymbolizeValueInputIdxs(const ComputeGraphPtr &graph,
                                                         std::set<size_t> &need_symbolize_value_idxs) {
  if (graph == nullptr) {
    return SUCCESS;
  }
  std::vector<int64_t> cached_idxs;
  if (ge::AttrUtils::GetListInt(graph, kNeedSymbolizeValueIdxsAttr, cached_idxs)) {
    for (const auto idx : cached_idxs) {
      need_symbolize_value_idxs.insert(static_cast<size_t>(idx));
    }
    return SUCCESS;
  }
  std::set<size_t> computed_idxs;
  for (const auto &node : graph->GetDirectNode()) {
    if (node == nullptr) {
      continue;
    }
    const auto &op_desc = node->GetOpDesc();
    if (op_desc == nullptr || !OpTypeUtils::IsDataNode(op_desc->GetType())) {
      continue;
    }
    int32_t data_index = -1;
    (void)AttrUtils::GetInt(op_desc, ATTR_NAME_INDEX, data_index);
    if (data_index >= 0 && NeedSymbolizeValueDataNode(node.get())) {
      computed_idxs.insert(static_cast<size_t>(data_index));
      GELOGI("graph %s input data index %d needs symbolize value.", graph->GetName().c_str(), data_index);
    }
  }
  std::vector<int64_t> cached_vec(computed_idxs.cbegin(), computed_idxs.cend());
  (void)ge::AttrUtils::SetListInt(graph, kNeedSymbolizeValueIdxsAttr, cached_vec);
  need_symbolize_value_idxs.insert(computed_idxs.cbegin(), computed_idxs.cend());
  return SUCCESS;
}

graphStatus ResolveIntegralDim(const Expression &total, const Expression &known, Expression &dynamic_dim) {
  int64_t total_value = 0L;
  int64_t known_value = 0L;
  if (!total.GetHint(total_value) || !known.GetHint(known_value) || known_value <= 0L || total_value < 0L ||
      (total_value % known_value) != 0L) {
    return UNSUPPORTED;
  }
  dynamic_dim = Symbol(total_value / known_value);
  ASSERT_SYMBOL_EQ(total, known * dynamic_dim);
  return SUCCESS;
}

}  // namespace ge
