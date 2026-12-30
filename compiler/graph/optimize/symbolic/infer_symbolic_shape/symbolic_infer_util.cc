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
#include <limits>
#include <unordered_set>
#include <vector>
#include "graph/symbolizer/symbolic.h"
#include "graph/symbolizer/symbolic_utils.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/constant_utils.h"
#include "graph/utils/type_utils.h"
#include "graph/custom_op_factory.h"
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

bool NeedSymbolizeValueDataNodeLegacy(const Node *data_node) {
  if (data_node == nullptr) {
    return false;
  }
  if (!IsWithinSymbolizeSizeLimit(data_node)) {
    const auto &op_desc = data_node->GetOpDesc();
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
  return declared || (has_value_kernel && IsValueRelayEligibleDataNode(data_node));
}

struct ValueTraceItem {
  const Node *node{nullptr};
  // 直连声明与间接传递对 Data 的类型和 Shape 准入不同，访问状态需分别去重。
  bool is_direct_value_dependency{false};
};

bool HasSubgraphNode(const ComputeGraphPtr &graph) {
  for (const auto &node : graph->GetDirectNode()) {
    if (node != nullptr && node->GetOpDesc() != nullptr && !node->GetOpDesc()->GetSubgraphInstanceNames().empty()) {
      return true;
    }
  }
  return false;
}

void CollectValueDependentInputEdges(const ComputeGraphPtr &graph, std::vector<ValueTraceItem> &worklist) {
  for (const auto &node : graph->GetDirectNode()) {
    if (node == nullptr || node->GetOpDesc() == nullptr) {
      continue;
    }
    const auto &op_desc = node->GetOpDesc();
    size_t invalid_index_num = 0UL;
    for (size_t i = 0U; i < op_desc->GetAllInputsSize(); ++i) {
      if (op_desc->GetInputDesc(i).IsValid() != GRAPH_SUCCESS) {
        ++invalid_index_num;
        continue;
      }
      const auto in_anchor = node->GetInDataAnchor(static_cast<int32_t>(i));
      const auto peer_anchor = in_anchor == nullptr ? nullptr : in_anchor->GetPeerOutAnchor();
      const size_t instance_index = i - invalid_index_num;
      if (peer_anchor != nullptr && SymbolicInferUtil::IsInputValueDependent(op_desc, instance_index)) {
        GELOGD("graph %s starts reverse value tracing from declared input %zu of node %s[%s].",
               graph->GetName().c_str(), instance_index, node->GetNamePtr(), node->GetTypePtr());
        worklist.push_back({peer_anchor->GetOwnerNodeBarePtr(), true});
      }
    }
  }
}

void EnqueueAllConnectedInputs(const Node *node, std::vector<ValueTraceItem> &worklist) {
  for (const auto *in_anchor : node->GetAllInDataAnchorsPtr()) {
    if (in_anchor == nullptr) {
      continue;
    }
    const auto peer_anchor = in_anchor->GetPeerOutAnchor();
    if (peer_anchor != nullptr) {
      worklist.push_back({peer_anchor->GetOwnerNodeBarePtr(), false});
    }
  }
}

void AddDataIndexIfEligible(const ComputeGraphPtr &graph, const Node *data_node, bool is_direct,
                            std::set<size_t> &result) {
  if (!IsWithinSymbolizeSizeLimit(data_node)) {
    GELOGI("graph %s data node %s is skipped by value symbolize size eligibility.", graph->GetName().c_str(),
           data_node->GetNamePtr());
    return;
  }
  if (!is_direct && !IsValueRelayEligibleDataNode(data_node)) {
    GELOGD("graph %s data node %s is skipped: indirect value tracing requires integer dtype and static shape.",
           graph->GetName().c_str(), data_node->GetNamePtr());
    return;
  }
  int32_t data_index = -1;
  if (!AttrUtils::GetInt(data_node->GetOpDesc(), ATTR_NAME_INDEX, data_index) || data_index < 0) {
    GELOGD("graph %s data node %s has no valid input index, skip value tracing result.", graph->GetName().c_str(),
           data_node->GetNamePtr());
    return;
  }
  if (result.insert(static_cast<size_t>(data_index)).second) {
    GELOGI("graph %s input data index %d needs value symbolization through %s path.", graph->GetName().c_str(),
           data_index, is_direct ? "direct declaration" : "indirect relay");
  }
}

std::set<size_t> TraceNeedSymbolizeDataIdxs(const ComputeGraphPtr &graph) {
  std::vector<ValueTraceItem> worklist;
  CollectValueDependentInputEdges(graph, worklist);
  std::unordered_set<const Node *> visited_direct;
  std::unordered_set<const Node *> visited_indirect;
  std::set<size_t> result;
  while (!worklist.empty()) {
    const ValueTraceItem item = worklist.back();
    worklist.pop_back();
    auto &visited = item.is_direct_value_dependency ? visited_direct : visited_indirect;
    if (item.node == nullptr || !visited.insert(item.node).second) {
      continue;
    }
    if (OpTypeUtils::IsDataNode(item.node->GetType())) {
      if (item.node->GetOwnerComputeGraphBarePtr() == graph.get()) {
        AddDataIndexIfEligible(graph, item.node, item.is_direct_value_dependency, result);
      } else {
        GELOGD("skip data node %s outside graph %s during reverse value tracing.", item.node->GetNamePtr(),
               graph->GetName().c_str());
      }
      continue;
    }
    const auto &op_desc = item.node->GetOpDesc();
    if (op_desc == nullptr) {
      continue;
    }
    if (ConstantUtils::IsConstant(op_desc)) {
      GELOGD("stop reverse value tracing at constant node %s[%s].", item.node->GetNamePtr(), item.node->GetTypePtr());
      continue;
    }
    if (SymbolicKernelFactory::GetInstance().Create(op_desc->GetType()) == nullptr &&
        !SymbolicInferUtil::FindCustomInferSymbolFunc(op_desc)) {
      GELOGD("stop reverse value tracing at node %s[%s]: no symbolic kernel or custom infer_symbol.",
             item.node->GetNamePtr(), item.node->GetTypePtr());
      continue;
    }
    EnqueueAllConnectedInputs(item.node, worklist);
  }
  return result;
}

std::set<size_t> ComputeNeedSymbolizeValueInputIdxsLegacy(const ComputeGraphPtr &graph) {
  std::set<size_t> computed_idxs;
  for (const auto &node : graph->GetInputNodes()) {
    if (node == nullptr || node->GetOpDesc() == nullptr || !OpTypeUtils::IsDataNode(node->GetType())) {
      continue;
    }
    int32_t data_index = -1;
    (void)AttrUtils::GetInt(node->GetOpDesc(), ATTR_NAME_INDEX, data_index);
    if (data_index >= 0 && NeedSymbolizeValueDataNodeLegacy(node.get())) {
      computed_idxs.insert(static_cast<size_t>(data_index));
      GELOGI("graph %s input data index %d needs symbolize value.", graph->GetName().c_str(), data_index);
    }
  }
  return computed_idxs;
}
}  // namespace

bool SymbolicInferUtil::NeedSymbolizeValueDataNode(const Node *data_node) {
  if (data_node == nullptr || !IsWithinSymbolizeSizeLimit(data_node)) {
    return NeedSymbolizeValueDataNodeLegacy(data_node);
  }
  const auto owner_graph = data_node->GetOwnerComputeGraph();
  int32_t data_index = -1;
  if (owner_graph != nullptr && data_node->GetOpDesc() != nullptr &&
      AttrUtils::GetInt(data_node->GetOpDesc(), ATTR_NAME_INDEX, data_index) && data_index >= 0) {
    std::set<size_t> need_symbolize_value_idxs;
    if (GetNeedSymbolizeValueInputIdxs(owner_graph, need_symbolize_value_idxs) != SUCCESS) {
      return false;
    }
    return need_symbolize_value_idxs.count(static_cast<size_t>(data_index)) > 0U;
  }
  GELOGD("data node %s has no owner graph or valid input index, use legacy local analysis.", data_node->GetNamePtr());
  return NeedSymbolizeValueDataNodeLegacy(data_node);
}

graphStatus SymbolicInferUtil::TryGetConstInt(const Expression &expr, int64_t &value) {
  if (expr.GetExprType() != ExprType::kExprConstantInteger) {
    return UNSUPPORTED;
  }
  return expr.GetConstValue(value) ? GRAPH_SUCCESS : UNSUPPORTED;
}

Status SymbolicInferUtil::BroadcastDim(const Expression &lhs, const Expression &rhs, Expression &out) {
  if (SymbolicUtils::StaticCheckEq(lhs, rhs) == TriBool::kTrue) {
    out = rhs.IsConstExpr() ? rhs : lhs;
    return SUCCESS;
  }
  if (SymbolicUtils::StaticCheckEq(rhs, kSymbolOne) == TriBool::kTrue) {
    out = lhs;
    return SUCCESS;
  }
  if (SymbolicUtils::StaticCheckEq(lhs, kSymbolOne) == TriBool::kTrue) {
    out = rhs;
    return SUCCESS;
  }
  int64_t lhs_hint = 0;
  int64_t rhs_hint = 0;
  GE_CHK_BOOL_RET_STATUS_NOLOG(lhs.GetHint(lhs_hint) && rhs.GetHint(rhs_hint), FAILED);
  if (lhs_hint == rhs_hint) {
    GE_CHK_BOOL_RET_STATUS_NOLOG(EXPECT_SYMBOL_EQ(lhs, rhs), FAILED);
    out = rhs.IsConstExpr() ? rhs : lhs;
    return SUCCESS;
  }
  if (rhs_hint == 1) {
    GE_CHK_BOOL_RET_STATUS_NOLOG(EXPECT_SYMBOL_EQ(rhs, kSymbolOne), FAILED);
    out = lhs;
    return SUCCESS;
  }
  if (lhs_hint == 1) {
    GE_CHK_BOOL_RET_STATUS_NOLOG(EXPECT_SYMBOL_EQ(lhs, kSymbolOne), FAILED);
    out = rhs;
    return SUCCESS;
  }
  return FAILED;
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
        Expression out_dim;
        if (BroadcastDim(b_shape[dim], s, out_dim) != SUCCESS) {
          GELOGE(ge::FAILED, "Symbol input0[%zu]:%s is not equal to input1[%zu]:%s which cannot broadcast.", true_idx,
                 b_shape[dim].Str().get(), true_idx, s.Str().get());
          return FAILED;
        }
        b_shape[dim] = std::move(out_dim);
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

CustomInferSymbolFunc SymbolicInferUtil::FindCustomInferSymbolFunc(const OpDescPtr &op_desc) {
  if (op_desc == nullptr) {
    return {};
  }
  SymbolicInferOp *symbolic_infer_op = nullptr;
  if (CustomOpFactory::IsExistOp(op_desc->GetTypePtr(), OpRegistrationPriority::kTop, OpEngine::kCustom)) {
    symbolic_infer_op =
        CustomOpFactory::GetCustomOpCommonCapability<SymbolicInferOp>(AscendString(op_desc->GetType().c_str()));
  }
  if (symbolic_infer_op != nullptr) {
    return [symbolic_infer_op](gert::InferSymbolContext *ctx) { return symbolic_infer_op->InferSymbol(ctx); };
  }
  const auto space_registry = gert::DefaultOpImplSpaceRegistryV2::GetInstance().GetSpaceRegistry(
      static_cast<gert::OppImplVersionTag>(op_desc->GetOppImplVersion()));
  const auto *functions = space_registry == nullptr ? nullptr : space_registry->GetOpImpl(op_desc->GetType().c_str());
  if (functions == nullptr) {
    return {};
  }
  return functions->infer_symbol;
}

Status SymbolicInferUtil::GetNeedSymbolizeValueInputIdxs(const ComputeGraphPtr &graph,
                                                         std::set<size_t> &need_symbolize_value_idxs) {
  if (graph == nullptr) {
    return SUCCESS;
  }
  std::vector<int64_t> cached_idxs;
  if (ge::AttrUtils::GetListInt(graph, kNeedSymbolizeValueIdxsAttr, cached_idxs)) {
    GELOGD("graph %s hits cached value symbolization input count %zu.", graph->GetName().c_str(), cached_idxs.size());
    for (const auto idx : cached_idxs) {
      need_symbolize_value_idxs.insert(static_cast<size_t>(idx));
    }
    return SUCCESS;
  }
  std::set<size_t> computed_idxs;
  if (HasSubgraphNode(graph)) {
    GELOGI("graph %s contains subgraph nodes, use legacy value input analysis.", graph->GetName().c_str());
    computed_idxs = ComputeNeedSymbolizeValueInputIdxsLegacy(graph);
  } else {
    computed_idxs = TraceNeedSymbolizeDataIdxs(graph);
  }
  GELOGD("graph %s value input analysis finishes with %zu indices.", graph->GetName().c_str(), computed_idxs.size());
  std::vector<int64_t> cached_vec(computed_idxs.cbegin(), computed_idxs.cend());
  (void)ge::AttrUtils::SetListInt(graph, kNeedSymbolizeValueIdxsAttr, cached_vec);
  need_symbolize_value_idxs.insert(computed_idxs.cbegin(), computed_idxs.cend());
  return SUCCESS;
}

graphStatus InferReshapeDims(const gert::SymbolShape &input_shape, const gert::SymbolTensor &shape_tensor,
                             std::vector<Expression> &dims) {
  if (!shape_tensor.HasValue() || shape_tensor.GetValueCount() == 0U) {
    return UNSUPPORTED;
  }
  dims.clear();
  size_t unknown_dim_idx = std::numeric_limits<size_t>::max();
  Expression known = kSymbolOne;
  std::vector<std::pair<Expression, int64_t>> guards;
  bool has_symbol_without_hint = false;
  for (size_t i = 0U; i < shape_tensor.GetValueCount(); ++i) {
    const auto dim_expr = shape_tensor.GetValue(i);
    int64_t dim = 0L;
    if (dim_expr.IsConstExpr()) {
      if (SymbolicInferUtil::TryGetConstInt(dim_expr, dim) != GRAPH_SUCCESS) {
        return UNSUPPORTED;
      }
    } else if (dim_expr.GetHint(dim)) {
      guards.emplace_back(dim_expr, dim);
    } else {
      has_symbol_without_hint = true;
      dims.emplace_back(dim_expr);
      known = known * dim_expr;
      continue;
    }
    if (dim == 0L) {
      GE_ASSERT_TRUE(i < input_shape.GetDimNum(), "Reshape dimension index[%zu] is out of range.", i);
      dims.emplace_back(input_shape.GetDim(i));
      known = known * input_shape.GetDim(i);
    } else if (dim > 0L) {
      dims.emplace_back(dim_expr);
      known = known * dim_expr;
    } else if (dim == -1L && unknown_dim_idx == std::numeric_limits<size_t>::max()) {
      unknown_dim_idx = i;
      dims.emplace_back(Symbol(1));
    } else {
      GE_ASSERT_TRUE(false, "Reshape dimension[%zu] has invalid value[%ld].", i, dim);
    }
  }
  const Expression output_size = known;
  const Expression input_size = input_shape.GetSymbolShapeSize();
  if (unknown_dim_idx == std::numeric_limits<size_t>::max()) {
    if (has_symbol_without_hint) {
      const Expression size_equal = sym::Eq(input_size, output_size).Simplify();
      if (!size_equal.IsConstExpr()) {
        return UNSUPPORTED;
      }
    }
    ASSERT_SYMBOL_EQ(input_size, output_size);
  } else {
    int64_t known_value = 0L;
    int64_t total_value = 0L;
    Expression dynamic_dim;
    const bool known_is_const = SymbolicInferUtil::TryGetConstInt(output_size, known_value) == GRAPH_SUCCESS;
    if (known_is_const && known_value == 1L) {
      dynamic_dim = input_size;
    } else {
      const bool total_is_const = SymbolicInferUtil::TryGetConstInt(input_size, total_value) == GRAPH_SUCCESS;
      if (total_is_const && known_is_const) {
        if (known_value <= 0L || total_value < 0L || (total_value % known_value) != 0L) {
          return UNSUPPORTED;
        }
        dynamic_dim = Symbol(total_value / known_value);
      } else {
        int64_t total_hint = 0L;
        int64_t known_hint = 0L;
        if (!input_size.GetHint(total_hint) || !output_size.GetHint(known_hint) || known_hint <= 0L ||
            total_hint < 0L || (total_hint % known_hint) != 0L) {
          return UNSUPPORTED;
        }
        dynamic_dim = input_size / output_size;
        Expression numer;
        Expression denom;
        dynamic_dim.AsNumerDenom(numer, denom);
        ASSERT_SYMBOL_EQ(sym::Mod(numer, denom), kSymbolZero);
      }
    }
    dims[unknown_dim_idx] = dynamic_dim;
  }
  for (const auto &guard : guards) {
    if (guard.second == 0L) {
      (void)EXPECT_SYMBOL_EQ(guard.first, kSymbolZero);
    } else if (guard.second == -1L) {
      (void)EXPECT_SYMBOL_EQ(guard.first, Symbol(-1));
    } else {
      (void)EXPECT_SYMBOL_GT(guard.first, kSymbolZero);
    }
  }
  return GRAPH_SUCCESS;
}

}  // namespace ge
