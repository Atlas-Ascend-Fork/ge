/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef COMPILER_GRAPH_FUSION_PATTERN_INTERNAL_H_
#define COMPILER_GRAPH_FUSION_PATTERN_INTERNAL_H_

#include <map>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/checker.h"
#include "ge/fusion/pattern.h"
#include "framework/common/debug/ge_log.h"
#include "framework/common/framework_types_internal.h"
#include "graph/anchor.h"
#include "graph/node.h"

namespace ge {
namespace fusion {
// pattern 侧只读索引（编译器内部）。
// pattern 的输出表（原 MatchResultImpl::PatternOutputs 的 3 个 map/set）与捕获表索引
// （原 CapturedTensors 的 pattern_captured_set_/pattern_captured_tensor_2_idx_）只依赖
// pattern 定义、与匹配结果无关。索引内聚在 PatternImpl 中惰性构建一次，跨
// MatchResult/跨 Run/跨线程共享；MatchResultImpl 的回溯快照拷贝由此只复制匹配结果
// 容器 + 共享索引的 shared_ptr（计数+1），不再重建/深拷贝 pattern 侧索引。
class PatternSideIndex {
 public:
  // ---- pattern 输出表（原 PatternOutputs）----
  [[nodiscard]] bool IsPatternOutput(const OutDataAnchorPtr &out_anchor) const {
    const auto iter = output_anchors_.find(out_anchor->GetOwnerNode());
    if (iter == output_anchors_.cend()) {
      return false;
    }
    return (iter->second.count(static_cast<size_t>(out_anchor->GetIdx())) > 0);
  }
  [[nodiscard]] bool IsPatternOutput(const NodePtr &node) const {
    return output_nodes_.count(node) > 0;
  }
  [[nodiscard]] bool HasOutput() const {
    return !output_anchors_.empty();
  }
  Status GetOutputIdx(const OutDataAnchorPtr &output_anchor, size_t &output_idx) const {
    const auto iter = out_data_anchor_2_out_idx_.find(output_anchor);
    if (iter == out_data_anchor_2_out_idx_.cend()) {
      const auto owner_node = output_anchor->GetOwnerNode();
      GE_ASSERT_NOTNULL(owner_node);
      GELOGE(FAILED, "Failed to find pattern output idx from Node[%s][%s] output idx[%d]", owner_node->GetNamePtr(),
             owner_node->GetTypePtr(), output_anchor->GetIdx());
      return FAILED;
    }
    output_idx = iter->second;
    return SUCCESS;
  }

  // ---- pattern 捕获表索引（原 CapturedTensors pattern 侧）----
  [[nodiscard]] bool IsCapturedAnchor(const OutDataAnchorPtr &out_anchor) const {
    return pattern_captured_set_.count(out_anchor) > 0;
  }
  [[nodiscard]] size_t GetCapturedIdx(const OutDataAnchorPtr &out_anchor) const {
    const auto iter = pattern_captured_tensor_2_idx_.find(out_anchor);
    return (iter == pattern_captured_tensor_2_idx_.cend()) ? kInvalidCapturedIdx : iter->second;
  }
  [[nodiscard]] size_t GetCapturedSize() const {
    return captured_size_;
  }
  static constexpr size_t kInvalidCapturedIdx = SIZE_MAX;

 private:
  friend class PatternSideIndexBuilder;
  std::set<NodePtr> output_nodes_;
  std::map<NodePtr, std::set<size_t>> output_anchors_;
  std::map<OutDataAnchorPtr, size_t> out_data_anchor_2_out_idx_;
  std::set<OutDataAnchorPtr> pattern_captured_set_;
  std::map<OutDataAnchorPtr, size_t> pattern_captured_tensor_2_idx_;
  size_t captured_size_ = 0U;
};

// 构建 pattern 侧只读索引（输出表 + 捕获表）。只依赖 Pattern 的公开接口，
// 可在 pattern 被多线程共享前由单个线程构建，也可由拥有该 pattern 的 matcher 构建。
std::shared_ptr<const PatternSideIndex> BuildPatternSideIndex(const Pattern &pattern);

// pattern 图的拓扑序是匹配前提，而 ComputeGraph::TopologicalSorting() 会改写图（重排节点、
// 刷新 OpDesc id）。调用方必须保证排序发生在 pattern 被多线程共享之前，或在拥有该 pattern
// 的线程上执行；排序失败（pattern 成环）由调用方按原有语义处理。
Status SortPatternGraph(const Pattern &pattern);

// 恢复 pattern 节点的 IR 定义。调用方必须保证恢复发生在 pattern 被多线程共享之前，
// 或在拥有该 pattern 的线程上执行；恢复完成后匹配阶段对 pattern 侧 OpDesc 只读。
Status RecoverPatternIrDefinitions(const Pattern &pattern);

// 匹配阶段的线程局部上下文：matcher 在构造 MatchResult 前设置当前 pattern 的 side index，
// MatchResultImpl 优先复用它，避免每个 MatchResult 重建索引。公开的 MatchResult 构造函数
// 在没有上下文时自行构建索引。上下文只在构造 MatchResult 的瞬间有效，由 RAII 守卫恢复。
struct PatternMatchContext {
  const Pattern *pattern = nullptr;
  std::shared_ptr<const PatternSideIndex> side_index;
};

PatternMatchContext &GetPatternMatchContext();

class PatternMatchContextGuard {
 public:
  PatternMatchContextGuard(const Pattern *pattern, std::shared_ptr<const PatternSideIndex> side_index) {
    auto &context = GetPatternMatchContext();
    saved_pattern_ = context.pattern;
    saved_side_index_ = std::move(context.side_index);
    context.pattern = pattern;
    context.side_index = std::move(side_index);
  }
  ~PatternMatchContextGuard() {
    auto &context = GetPatternMatchContext();
    context.pattern = saved_pattern_;
    context.side_index = std::move(saved_side_index_);
  }
  PatternMatchContextGuard(const PatternMatchContextGuard &) = delete;
  PatternMatchContextGuard &operator=(const PatternMatchContextGuard &) = delete;

 private:
  const Pattern *saved_pattern_ = nullptr;
  std::shared_ptr<const PatternSideIndex> saved_side_index_;
};

}  // namespace fusion
}  // namespace ge
#endif  // COMPILER_GRAPH_FUSION_PATTERN_INTERNAL_H_
