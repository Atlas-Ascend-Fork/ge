/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef COMPILER_GRAPH_FUSION_PASS_PASS_FUSION_INDEX_H_
#define COMPILER_GRAPH_FUSION_PASS_PASS_FUSION_INDEX_H_

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "framework/common/framework_types_internal.h"
#include "graph/compute_graph.h"
#include "graph/utils/constant_utils.h"

namespace ge {
namespace fusion {
// OpType -> 目标图节点列表索引。
// 生命周期 = 单次 RunPatternFusion 调用（单 pass 单图）：入口构建一次、pass 内全部 pattern
// 与全部 MatchNext 共享、替换后经 NotifyGraphAppended 增量追加、Run 结束随栈销毁。
// 索引跨多个 matcher 存活，而被替换/剪枝移出目标图的节点会在最后一个持有其 NodePtr 的
// matcher 析构时被释放，故桶内持非拥有弱引用：weak_ptr 经 lock() 区分 "已释放"（返回 null）
// 与 "已移出图但仍存活"（owner graph 为 null），两者都跳过——候选序列与全图重扫一致，
// 且不延长被删节点生命周期。
using OpType2WeakNodes = std::unordered_map<std::string, std::vector<std::weak_ptr<Node>>>;

// 索引 key 归一化：Const/Constant 统一为 CONSTANT，与匹配侧判定完全一致，
// 避免剪枝与匹配判定不一致导致误剪枝。
inline std::string GetFusionOpType(const NodePtr &node) {
  if (ConstantUtils::IsConstant(node)) {
    return CONSTANT;
  }
  return node->GetTypePtr();
}

// 全图扫描（nodes_ 为 std::list，按插入顺序遍历），顺序 = 每次 MatchNext 重扫的
// 发现顺序。仅对外路径使用：持有非拥有裸指针，但调用期内目标图存活，不存在悬垂。
using OpType2Nodes = std::unordered_map<std::string, std::vector<Node *>>;

inline void CollectDirectOpTypeToNodes(const ComputeGraphPtr &compute_graph, OpType2Nodes &optype_2_nodes) {
  for (const auto node : compute_graph->GetDirectNodePtr()) {
    optype_2_nodes[GetFusionOpType(node->shared_from_this())].emplace_back(node);
  }
}

class PassFusionIndex {
 public:
  // pass 入口构建一次 O(N)。构建失败时回退到 matcher 级全量重扫，不影响正确性。
  explicit PassFusionIndex(const ComputeGraphPtr &compute_graph) : target_graph_(compute_graph) {
    RebuildFromGraph();
  }

  // 类型预剪枝查询：pattern 任一输出类型在目标图中不存在时，该 pattern 必然 0 命中。
  // 索引每 pass 起点重建且 pass 内增量精确，不存在陈旧条目；"类型存在但节点已删"只会导致
  // 不剪枝（进入匹配后由弱引用 lock()/owner 判定过滤），方向保守，不会误剪枝。
  bool HasOpType(const std::string &op_type) const {
    return optype_2_nodes_.find(op_type) != optype_2_nodes_.cend();
  }

  // 候选来源：类型桶（可能为 nullptr，表示该类型不存在）。桶 append-only、持非拥有弱引用，
  // matcher 侧经 lock() 取规范 NodePtr 后按水位增量消费，新增条目按目标图插入顺序追加。
  const std::vector<std::weak_ptr<Node>> *GetNodesByType(const std::string &op_type) const {
    const auto iter = optype_2_nodes_.find(op_type);
    return (iter == optype_2_nodes_.cend()) ? nullptr : &(iter->second);
  }

  // 增量维护：替换成功后按目标图插入顺序追加实际移入目标图的新节点
  // （backup 拷贝中的节点，由内部替换入口出参返回）。对当前正在消费的 matcher，追加到桶尾
  // 与全图重扫的发现顺序一致（新节点在目标图中连续排布且此前均未出现过）；但新节点在目标图中
  // 是插在被替换子图首节点之后（图中部），与桶尾位置不同，故对之后新建的 matcher 不等价。
  // 置顺序脏标记，由下一个 pattern 边界的 ResyncOrderIfNeeded 消除该差异。
  void NotifyGraphAppended(const std::vector<NodePtr> &appended_nodes) {
    for (const auto &node : appended_nodes) {
      if ((node == nullptr) || (node->GetOwnerComputeGraph() == nullptr)) {
        continue;
      }
      optype_2_nodes_[GetFusionOpType(node)].emplace_back(node);
    }
    order_dirty_ = true;
  }

  // 按当前图序整体重建索引，使桶顺序重新等于目标图的节点顺序——新建 matcher 从水位 0 消费整桶
  // 时，其候选序列即与全图重扫的发现顺序逐项一致。自上次构建以来未发生过替换时为空操作，
  // 因此全程无命中的 pass 不付任何额外开销。
  // 调用约束：重建会使先前 GetNodesByType 返回的桶指针失效、并重置桶内位置语义，故只能在
  // 没有 matcher 正在按水位消费桶时调用（RunPatternFusion 的 pattern 循环边界即满足此条件，
  // matcher 为该循环体内的局部对象，进入下一轮前已析构）。
  void ResyncOrderIfNeeded() {
    if (!order_dirty_) {
      return;
    }
    RebuildFromGraph();
    order_dirty_ = false;
  }

 private:
  void RebuildFromGraph() {
    OpType2WeakNodes rebuilt;
    for (const auto node : target_graph_->GetDirectNodePtr()) {
      const auto node_ptr = node->shared_from_this();
      rebuilt[GetFusionOpType(node_ptr)].emplace_back(node_ptr);
    }
    optype_2_nodes_.swap(rebuilt);
  }

  ComputeGraphPtr target_graph_;
  OpType2WeakNodes optype_2_nodes_;
  bool order_dirty_ = false;
};
}  // namespace fusion
}  // namespace ge
#endif  // COMPILER_GRAPH_FUSION_PASS_PASS_FUSION_INDEX_H_
