/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef COMPILER_GRAPH_FUSION_PATTERN_MATCHER_IMPL_H_
#define COMPILER_GRAPH_FUSION_PATTERN_MATCHER_IMPL_H_

#include <atomic>
#include <memory>
#include <queue>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

#include "common/checker.h"
#include "base/common/plugin/ge_make_unique_util.h"
#include "framework/common/debug/ge_log.h"
#include "ge/fusion/match_result.h"
#include "ge/fusion/pattern.h"
#include "ge/fusion/pattern_matcher_config.h"
#include "graph/compute_graph.h"
#include "graph/fusion/fusion_utils.h"
#include "graph/fusion/pass/pass_fusion_index.h"
#include "graph/fusion/pattern_internal.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"
#include "node_matcher.h"

namespace ge {
namespace fusion {
// PatternMatcher 的编译器内部实现（自 pattern_matcher.cc 抽出；RunPatternFusion 直接构造
// impl 并注入 pass 级索引，不经对外 PatternMatcher 类）。
// 两种构造形态：
//  1) 拥有 pattern、无索引：对外 PatternMatcher 类使用，每次 MatchNext 全图重扫；
//  2) 非拥有 pattern + PassFusionIndex 注入：RunPatternFusion 内部路径使用（索引增量候选）。
using PDataAnchor2TDataAnchor = std::pair<OutDataAnchorPtr, OutDataAnchorPtr>;

inline bool IsGraphData(const NodePtr &node) {
  return strcmp(node->GetTypePtr(), DATA) == 0;
}

inline std::string GetOpType(const NodePtr &node) {
  return GetFusionOpType(node);
}

inline bool IsGraphNetOutput(const NodePtr &node) {
  return strcmp(node->GetTypePtr(), NETOUTPUT) == 0;
}

inline bool IsControlEdgeExist(const NodePtr &node, std::stringstream &detail) {
  if ((node->GetInControlNodesSize() != 0U || node->GetOutControlNodesSize() != 0U)) {
    detail << "Node[" << node->GetNamePtr() << "] has control edge";
    return true;
  }
  return false;
}

inline bool IsDynamicIONode(const NodePtr &node, std::stringstream &detail) {
  const auto ir_outputs = node->GetOpDesc()->GetIrOutputs();
  for (const auto &output_name_2_output_type : ir_outputs) {
    if (output_name_2_output_type.second == IrOutputType::kIrOutputDynamic) {
      detail << "Node[" << node->GetNamePtr() << "] output name:[" << output_name_2_output_type.first
             << "] is dynamic output.";
      return true;
    }
  }

  const auto ir_inputs = node->GetOpDesc()->GetIrInputs();
  for (const auto &input_name_2_input_type : ir_inputs) {
    if (input_name_2_input_type.second == IrInputType::kIrInputDynamic) {
      detail << "Node[" << node->GetNamePtr() << "] input name:[" << input_name_2_input_type.first
             << "] is dynamic input.";
      return true;
    }
  }
  return false;
}

inline Status ValidatePattern(const ComputeGraphPtr &pattern_graph) {
  std::stringstream invalid_reason;
  invalid_reason << "Pattern[" << pattern_graph->GetName() << "] is invalid. Reason: ";
  if (!pattern_graph->GetAllSubgraphs().empty()) {
    invalid_reason << "It has subgraph.";
    GELOGE(FAILED, "%s", invalid_reason.str().c_str());
    return FAILED;
  }

  for (const auto &node : pattern_graph->GetDirectNode()) {
    if (IsGraphData(node) || IsGraphNetOutput(node)) {
      continue;
    }
    GE_ASSERT_TRUE(!IsControlEdgeExist(node, invalid_reason), invalid_reason.str().c_str());
    GE_ASSERT_TRUE(!IsDynamicIONode(node, invalid_reason), invalid_reason.str().c_str());
  }
  // 拓扑排序由调用方在 pattern 被多线程共享前完成（缓存发布前，或拥有线程的 Initialize），
  // 结构校验阶段只读，不再改写图。
  return SUCCESS;
}

inline NodeIo ToNodeIo(const OutDataAnchorPtr &out_data_anchor) {
  GNode owner_node = NodeAdapter::Node2GNode(out_data_anchor->GetOwnerNode());
  return {owner_node, out_data_anchor->GetIdx()};
}

// Matcher 内部选项。
struct MatcherOptions {
  // pattern 侧信息预计算开关：生产默认开启；关闭时走原热路径逐次求值。
  bool enable_precalc = true;
  // 仅 UT 使用：统计完整匹配的 boundary 校验次数，用于验证快路径失败不再重复搜索。
  std::atomic<uint64_t> *boundary_validation_count = nullptr;
};

// pattern output匹配到的node称为匹配坐标MatchCoordinate
struct MatchCoordinate {
 public:
  bool IsValid() const {
    return node->GetOwnerComputeGraph() != nullptr;
  }
  MatchCoordinate(const NodePtr &target_node, size_t pattern_output_index)
      : node(target_node), pattern_output_idx(pattern_output_index) {}
  NodePtr node;
  size_t pattern_output_idx;  // 对应在pattern中的第几个输出
};
using MatchCoordinatePtr = std::shared_ptr<MatchCoordinate>;

struct MatchCoordinateSeq {
 public:
  explicit MatchCoordinateSeq() : coordinates_sets_(), coordinates_(), sliding_cursor_(-1) {}

  explicit MatchCoordinateSeq(const std::vector<MatchCoordinatePtr> &coordinates)
      : coordinates_(coordinates), sliding_cursor_(-1) {
    for (const auto &cor : coordinates) {
      coordinates_sets_.emplace(cor->node);
    }
  }

  void ResetSlidingCursor() {
    sliding_cursor_ = -1;
  }

  // should check whether has_next outside
  MatchCoordinatePtr NextMatchCoordinate() {
    return HasNext() ? coordinates_[++sliding_cursor_] : nullptr;
  }

  void AppendCoordinate(const MatchCoordinatePtr &cor) {
    if (coordinates_sets_.emplace(cor->node).second) {
      coordinates_.emplace_back(cor);
    }
  }

  size_t Size() const {
    return coordinates_.size();
  }

 private:
  bool HasNext() const {
    return (sliding_cursor_ + 1) < static_cast<int64_t>(coordinates_.size());
  }

  std::unordered_set<NodePtr> coordinates_sets_;
  std::vector<MatchCoordinatePtr> coordinates_;
  int64_t sliding_cursor_ = -1L;
};

inline std::vector<OutDataAnchorPtr> GetAllOutDataAnchors(const ComputeGraphPtr &compute_graph) {
  std::vector<OutDataAnchorPtr> output_anchors;
  for (const auto &node : compute_graph->GetDirectNode()) {
    if (!IsGraphNetOutput(node)) {
      continue;
    }
    for (const auto &in_data_anchor : node->GetAllInDataAnchorsPtr()) {
      if (in_data_anchor == nullptr) {
        continue;
      }
      output_anchors.emplace_back(in_data_anchor->GetPeerOutAnchor());
    }
  }
  return output_anchors;
}

// 完整匹配成功且边界校验通过时，把已 Init 的 InnerSubgraphBoundary
// （含 BFS 收集的节点集合）缓存进 matcher，由 RunPatternFusion 经 TakeValidatedBoundary
// 取走并贯穿替换链复用——消除 MarkPassName 与替换入口对同一 boundary 的重复 Init/重收集
// （一次成功匹配原需 3 次 BFS：matcher 校验 + MarkPassName + Replace 入口）。
class PatternMatcherImpl {
 public:
  PatternMatcherImpl() = delete;
  explicit PatternMatcherImpl(std::unique_ptr<Pattern> pattern, ComputeGraphPtr target_graph)
      : PatternMatcherImpl(std::move(pattern), std::move(target_graph), nullptr) {}
  PatternMatcherImpl(std::unique_ptr<Pattern> pattern, ComputeGraphPtr target_graph,
                     std::unique_ptr<PatternMatcherConfig> matcher_config)
      : config_(matcher_config == nullptr ? PatternMatcherConfigBuilder().Build() : std::move(matcher_config)),
        owned_pattern_(std::move(pattern)),
        pattern_(owned_pattern_.get()),
        target_graph_(std::move(target_graph)) {}
  // RunPatternFusion 内部路径：非拥有 pattern + pass 级索引注入。
  // pattern 生命周期由调用方（RunPatternFusion 的 patterns 容器）覆盖本 impl 生命周期。
  PatternMatcherImpl(const Pattern *pattern, ComputeGraphPtr target_graph,
                     std::unique_ptr<PatternMatcherConfig> matcher_config, PassFusionIndex *fusion_index)
      : PatternMatcherImpl(pattern, std::move(target_graph), std::move(matcher_config), fusion_index, MatcherOptions(),
                           nullptr) {}
  // enable_precalc=false 时关闭 pattern 侧预计算，走原热路径求值。
  PatternMatcherImpl(const Pattern *pattern, ComputeGraphPtr target_graph,
                     std::unique_ptr<PatternMatcherConfig> matcher_config, PassFusionIndex *fusion_index,
                     MatcherOptions matcher_options, std::shared_ptr<const PatternSideIndex> side_index = nullptr)
      : config_(matcher_config == nullptr ? PatternMatcherConfigBuilder().Build() : std::move(matcher_config)),
        pattern_(pattern),
        side_index_(std::move(side_index)),
        target_graph_(std::move(target_graph)),
        fusion_index_(fusion_index),
        matcher_options_(matcher_options) {}

  /**
   * init pattern matcher
   * 1. check pattern valid
   * 2. get all matched out nodes in target graph
   * @return
   */
  Status Initialize() {
    if (!has_inited) {
      GE_ASSERT_SUCCESS(InitNodeMatchers());
      auto pattern_graph = pattern_->GetGraph();
      auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern_graph);
      // 拥有形态（对外 PatternMatcher）：pattern 由本 matcher 独占，首次 Initialize 时完成
      // 排序、IR 定义恢复与 side index 构建，全程在拥有线程上执行，不需要同步。
      // 非拥有形态（RunPatternFusion/缓存路径）：pattern 已在发布前完成排序和 IR 恢复，
      // side index 由调用方传入；未传入时只读构建（pattern 已不可变，线程安全）。
      if (owned_pattern_ != nullptr) {
        GE_ASSERT_SUCCESS(SortPatternGraph(*pattern_));
        if (config_->IsEnableIrAttrMatch()) {
          GE_ASSERT_SUCCESS(RecoverPatternIrDefinitions(*pattern_));
        }
        side_index_ = BuildPatternSideIndex(*pattern_);
        GE_ASSERT_NOTNULL(side_index_);
      } else if (side_index_ == nullptr) {
        side_index_ = BuildPatternSideIndex(*pattern_);
        GE_ASSERT_NOTNULL(side_index_);
      }
      GE_ASSERT_SUCCESS(ValidatePattern(pattern_compute_graph));

      pattern_out_anchors_ = GetAllOutDataAnchors(pattern_compute_graph);
      if (pattern_out_anchors_.empty()) {
        GELOGW("Pattern graph %s has no output which is invalid pattern graph.",
               pattern_compute_graph->GetName().c_str());
        return FAILED;
      }
      for (const auto &out_anchor : pattern_out_anchors_) {
        if (out_anchor == nullptr) {
          GELOGE(FAILED, "Pattern graph %s has an unconnected NetOutput input.",
                 pattern_compute_graph->GetName().c_str());
          return FAILED;
        }
      }
      if (fusion_index_ != nullptr) {
        bucket_watermarks_.assign(pattern_out_anchors_.size(), 0U);
      }
      if (matcher_options_.enable_precalc) {
        PrecalcPatternInfo(pattern_compute_graph);
      }
    }
    // coordinate需要更新，需要根据目标图实时刷新
    if (fusion_index_ != nullptr) {
      // 索引增量模式：首次从索引桶全量收集候选，后续仅消费桶内水位之后的新增节点
      // （替换经 NotifyGraphAppended 追加），不再全图重扫。已删节点不进候选。
      GE_ASSERT_SUCCESS(SyncMatchCoordinatesFromIndex());
    } else {
      GE_ASSERT_SUCCESS(UpdateAllMatchCoordinates(target_graph_, pattern_out_anchors_, idx_2_coordinate_seqs_));
    }
    GE_ASSERT_TRUE(idx_2_coordinate_seqs_.size() == pattern_out_anchors_.size());

    has_inited = true;
    return SUCCESS;
  }
  /**
   * 匹配算法
   * 以多输出的pattern graph为例
   *     A               A'         A''
   *    / \             / \        / \
   *   B  C            B'  C'     B''  C''
   * 以第0个输出的matched nodes {B', B''}为匹配序列
   *
   *
   * @param target_graph
   * @return
   */
  std::unique_ptr<MatchResult> MatchNext() {
    GE_ASSERT_SUCCESS(Initialize(), "Failed to init pattern matcher.");
    // 算法以第0个输出匹配到的nodes为匹配序列，第0个输出对应的匹配坐标称为 主要匹配坐标 MainMatchCoordinate。
    // idx_2_coordinate_seqs_ at least has 1 element, checked in Initialize
    auto &main_coordinate_seq = idx_2_coordinate_seqs_[0];
    // 每次外层调用沿主序列推进一个主坐标。若当前主坐标找不到一致的完整匹配，则继续尝试下一个主坐标，
    // 而不是中断整个匹配：旧实现会因某个次输出的候选游标耗尽就直接 return nullptr，且次输出游标跨主坐标
    // 从不重置，当第0个输出的producer多于后续输出时，会漏掉后面本应命中的图实例。
    // 维测：打印各pattern输出在目标图中收集到的候选producer个数。历史bug正是各输出候选数不一致
    // （如第0个输出5个、第1个输出4个）时，次输出游标耗尽提前中断匹配，这里把候选规模显式记录下来。
    for (size_t i = 0U; i < idx_2_coordinate_seqs_.size(); ++i) {
      GELOGD("[MATCH]Pattern output[%zu] collected %zu candidate producer(s) in target graph.", i,
             idx_2_coordinate_seqs_[i].Size());
    }
    MatchCoordinatePtr main_coordinate;
    while ((main_coordinate = main_coordinate_seq.NextMatchCoordinate()) != nullptr) {
      if (!main_coordinate->IsValid()) {
        GELOGD("[MATCH]Skip invalid main coordinate (node already removed from graph).");
        continue;
      }
      GELOGD("[MATCH]Start match main coordinate [%s][%s]", main_coordinate->node->GetNamePtr(),
             main_coordinate->node->GetTypePtr());
      std::unique_ptr<MatchResult> match;
      {
        // 把当前 pattern 的 side index 交给 MatchResult 构造函数复用，避免每个匹配结果重建索引。
        PatternMatchContextGuard context_guard(pattern_, side_index_);
        match = MakeUnique<MatchResult>(pattern_);
      }
      GE_ASSERT_NOTNULL(match);
      // 先匹配第0个输出（主坐标）的分支
      if (!MatchBranchByOutTensor(main_coordinate->node, pattern_out_anchors_[0], *match)) {
        GELOGD("[MATCH][MISS]Main coordinate [%s][%s] branch mismatch, try next main coordinate.",
               main_coordinate->node->GetNamePtr(), main_coordinate->node->GetTypePtr());
        continue;
      }
      // 再回溯匹配剩余输出（1..N-1）的一致坐标，命中且边界合法则返回
      if (MatchRemainingOutputs(1U, *match)) {
        GELOGD("[MATCH][FOUND] %s", match->ToAscendString().GetString());
        return match;
      }
      // 关键：当前主坐标找不到一致的完整匹配，回退到下一个主坐标继续，而非中断整个匹配（旧bug即在此中断）
      GELOGD(
          "[MATCH][BACKTRACK]Main coordinate [%s][%s] matched output0 but no consistent assignment "
          "for remaining outputs, backtrack to next main coordinate.",
          main_coordinate->node->GetNamePtr(), main_coordinate->node->GetTypePtr());
    }
    GELOGD("[MATCH]All main coordinates exhausted, no more match.");
    return nullptr;
  }

  // 取走上一次成功匹配缓存的已验证 boundary（替换链复用，含 BFS 收集的节点集合）。
  std::shared_ptr<const InnerSubgraphBoundary> TakeValidatedBoundary() const {
    return validated_boundary_;
  }

 private:
  bool IsNodeMatchWith(const NodePtr &p_node, const NodePtr &t_node) const {
    return GetNodeMatcher(p_node)->IsMatch(p_node, t_node);
  }
  bool MatchBranchByOutTensor(const NodePtr &t_out_node, const OutDataAnchorPtr &p_out_anchor,
                              MatchResult &match_ret) const;
  // 在输出 0..out_idx-1 已匹配（结果累积在 match 中）的前提下，回溯匹配输出 out_idx..N-1。
  // 每个输出层都先重置自身候选游标再遍历全部候选，并对 match 做快照以支持失败回溯；
  // 所有输出匹配完成且边界合法时返回 true，并将完整匹配结果写回 match。
  bool MatchRemainingOutputs(size_t out_idx, MatchResult &match);
  // pattern 侧输入候选预计算查表（关闭时回退原逐次收集，语义一致）
  bool ElectQualifiedInputsCandidate(const NodePtr &p_node, const NodePtr &t_node,
                                     std::queue<PDataAnchor2TDataAnchor> &anchor_pairs_queue) const;
  // 完整匹配的边界校验（原 IsValidMatch），通过后缓存已 Init 的 InnerSubgraphBoundary
  bool ValidateAndCacheBoundary(const MatchResult &match);
  Status GetMatchCoordinatesByIdx(const ge::ComputeGraphPtr &t_graph, const NodePtr &p_output_node,
                                  const size_t p_output_idx, MatchCoordinateSeq &cor_seq) const;

  Status UpdateAllMatchCoordinates(const ComputeGraphPtr &t_graph,
                                   const std::vector<OutDataAnchorPtr> &p_idx_2_out_anchors,
                                   std::vector<MatchCoordinateSeq> &matched_cor_seq) const;
  // 从 pass 级索引桶按水位增量消费候选。桶 append-only，水位只进不退；
  // 与"每次全扫 + AppendCoordinate 去重"产出完全一致的候选序列。
  Status SyncMatchCoordinatesFromIndex();
  Status InitNodeMatchers();
  // pattern 侧信息预计算——对不变 pattern 节点预建 matcher 类型映射
  // （GetNodeMatcher 的 strcmp + IsRealConst 判定）、输入 peer out anchor 序列与
  // IsGraphData 标记（ElectQualifiedInputsCandidate 的 pattern 侧收集结果），
  // 匹配热路径查表，消除每次匹配尝试的重复求值与 pattern 侧容器分配。
  void PrecalcPatternInfo(const ComputeGraphPtr &pattern_compute_graph);
  // 热路径查表：pattern 节点预计算表未命中时回退原逐次求值（防御）
  const NodeMatcher *GetNodeMatcher(const NodePtr &node) const;
  bool IsGraphDataPatternNode(const NodePtr &node) const;
  bool has_inited = false;
  std::unique_ptr<PatternMatcherConfig> config_;
  std::unique_ptr<Pattern> owned_pattern_;              // 拥有形态（对外 PatternMatcher）非空；内部非拥有形态为空
  const Pattern *pattern_ = nullptr;                    // 指向 owned_pattern_ 或调用方注入的非拥有 pattern
  std::shared_ptr<const PatternSideIndex> side_index_;  // 拥有形态在 Initialize 构建；非拥有形态由调用方传入
  ComputeGraphPtr target_graph_;
  PassFusionIndex *fusion_index_ = nullptr;  // null = 全量重扫（对外类路径）
  std::vector<size_t> bucket_watermarks_;    // 索引模式：每个 pattern 输出已消费的桶条目数

  std::unique_ptr<NodeMatcher> data_matcher_{nullptr};
  std::unique_ptr<NodeMatcher> const_matcher_{nullptr};
  std::unique_ptr<NodeMatcher> normal_matcher_{nullptr};

  // ---- pattern 侧预计算表（enable_precalc=false 时保持为空，走原热路径）----
  MatcherOptions matcher_options_;
  std::unordered_map<NodePtr, const NodeMatcher *> p_node_2_matcher_;  // 类型判定结果
  std::unordered_map<NodePtr, std::vector<std::pair<OutDataAnchorPtr, bool /*is_graph_data*/>>>
      p_node_2_sorted_inputs_;                      // 输入 peer out anchor 序列 + IsGraphData 标记
  std::unordered_set<NodePtr> p_graph_data_nodes_;  // pattern 输入 Data 节点集合

  std::vector<OutDataAnchorPtr> pattern_out_anchors_;
  // pattern输出索引在target graph中的匹配到的坐标队列
  std::vector<MatchCoordinateSeq> idx_2_coordinate_seqs_;
  // 上一次成功匹配的已验证 boundary（完整匹配且 IsValidMatch 通过后缓存，
  // 由 RunPatternFusion 取走贯穿替换链复用；下一次 MatchNext 覆盖）
  std::shared_ptr<const InnerSubgraphBoundary> validated_boundary_{nullptr};
};

/*
 * 若返回false表示其输入node不匹配
 * pattern 侧输入 peer out anchor 序列与 IsGraphData 标记预计算查表
 *（enable_precalc=false 或表未命中时回退原逐次收集，语义一致）
 */
inline bool PatternMatcherImpl::ElectQualifiedInputsCandidate(
    const NodePtr &p_node, const NodePtr &t_node, std::queue<PDataAnchor2TDataAnchor> &anchor_pairs_queue) const {
  const auto t_input_nodes_2_out_anchor = t_node->GetInDataNodesAndAnchors();
  std::vector<std::pair<OutDataAnchorPtr, bool>> fallback_inputs;
  const std::vector<std::pair<OutDataAnchorPtr, bool>> *p_inputs = nullptr;
  if (!p_node_2_sorted_inputs_.empty()) {
    const auto iter = p_node_2_sorted_inputs_.find(p_node);
    if (iter != p_node_2_sorted_inputs_.cend()) {
      p_inputs = &(iter->second);
    }
  }
  if (p_inputs == nullptr) {
    const auto p_input_nodes_2_out_anchor = p_node->GetInDataNodesAndAnchors();
    fallback_inputs.reserve(p_input_nodes_2_out_anchor.size());
    for (const auto &input_2_anchor : p_input_nodes_2_out_anchor) {
      const auto p_peer_in_out_anchor = input_2_anchor.second;
      fallback_inputs.emplace_back(p_peer_in_out_anchor, IsGraphData(p_peer_in_out_anchor->GetOwnerNode()));
    }
    p_inputs = &fallback_inputs;
  }
  // todo need check in data sequence is fine
  // todo data may match more than one node
  if (p_inputs->size() != t_input_nodes_2_out_anchor.size()) {
    GELOGD("[MATCH][SKIP]p node [%s] input nodes size[%zu], t node [%s] input nodes size[%zu]", p_node->GetTypePtr(),
           p_node->GetInDataNodesSize(), t_node->GetNamePtr(), t_node->GetInDataNodesSize());
    return false;
  }
  for (size_t i = 0U; i < p_inputs->size(); ++i) {
    const auto &p_peer_in_out_anchor = p_inputs->at(i).first;
    const auto t_peer_in_out_anchor = t_input_nodes_2_out_anchor.at(i).second;
    if (!p_inputs->at(i).second) {
      if (p_peer_in_out_anchor->GetIdx() != t_peer_in_out_anchor->GetIdx()) {
        return false;
      }
    }
    anchor_pairs_queue.emplace(p_peer_in_out_anchor, t_peer_in_out_anchor);
  }
  return true;
}

inline Status PatternMatcherImpl::UpdateAllMatchCoordinates(const ComputeGraphPtr &t_graph,
                                                            const std::vector<OutDataAnchorPtr> &p_idx_2_out_anchors,
                                                            std::vector<MatchCoordinateSeq> &matched_cor_seq) const {
  // std::vector<MatchCoordinateSeq> t_idx_2_out_nodes;
  for (size_t i = 0U; i < p_idx_2_out_anchors.size(); ++i) {
    auto idx_of_output = i;
    auto &p_out_data_anchor = p_idx_2_out_anchors[i];
    auto p_out_node = p_out_data_anchor->GetOwnerNode();
    if (matched_cor_seq.size() > i) {
      // 已存在主坐标序列，更新
      GE_ASSERT_SUCCESS(GetMatchCoordinatesByIdx(t_graph, p_out_node, idx_of_output,
                                                 matched_cor_seq[i]));  // 可以挪到matchbranch里面做
    } else {
      MatchCoordinateSeq cor_seq;
      GE_ASSERT_SUCCESS(
          GetMatchCoordinatesByIdx(t_graph, p_out_node, idx_of_output, cor_seq));  // 可以挪到matchbranch里面做
      matched_cor_seq.emplace_back(cor_seq);
    }
  }
  return SUCCESS;
}

inline Status PatternMatcherImpl::GetMatchCoordinatesByIdx(const ge::ComputeGraphPtr &t_graph,
                                                           const NodePtr &p_output_node, const size_t p_output_idx,
                                                           MatchCoordinateSeq &cor_seq) const {
  OpType2Nodes t_optype_2_nodes;
  CollectDirectOpTypeToNodes(t_graph, t_optype_2_nodes);

  GE_ASSERT_NOTNULL(p_output_node);
  // todo add fuzzy node type
  auto op_type = GetOpType(p_output_node);
  auto iter = t_optype_2_nodes.find(op_type);
  if (iter == t_optype_2_nodes.cend()) {
    return SUCCESS;
  }
  for (const auto &node : iter->second) {
    if (IsNodeMatchWith(p_output_node, node->shared_from_this())) {
      MatchCoordinatePtr coordinate = std::make_shared<MatchCoordinate>(node->shared_from_this(), p_output_idx);
      GE_ASSERT_NOTNULL(coordinate);
      cor_seq.AppendCoordinate(coordinate);
      GELOGD("Got coordinate [%zu][%s][%s]", p_output_idx, node->GetTypePtr(), node->GetNamePtr());
    }
  }
  return SUCCESS;
}

// 从索引桶增量收集候选。桶内条目顺序 = 本 pattern 起点时的目标图节点顺序（索引在每个 pattern
// 起点按当前图序重建）+ NotifyGraphAppended 追加的新节点顺序（新节点在目标图中连续排布且此前
// 均未出现过，故追加顺序 == 全图重扫的发现顺序），与每次 MatchNext 全图重扫的候选发现顺序
// 一致；桶持弱引用，经 lock() 取规范 NodePtr（与 GetMatchCoordinatesByIdx 一致），
// AppendCoordinate 的去重集合保证相同的 append-only 语义。
inline Status PatternMatcherImpl::SyncMatchCoordinatesFromIndex() {
  for (size_t i = 0U; i < pattern_out_anchors_.size(); ++i) {
    if (pattern_out_anchors_[i] == nullptr) {
      GELOGE(FAILED, "Pattern output anchor is null.");
      return FAILED;
    }
    if (idx_2_coordinate_seqs_.size() <= i) {
      idx_2_coordinate_seqs_.emplace_back();
    }
    auto &cor_seq = idx_2_coordinate_seqs_[i];
    const auto p_output_node = pattern_out_anchors_[i]->GetOwnerNode();
    const auto *bucket = fusion_index_->GetNodesByType(GetOpType(p_output_node));
    if (bucket == nullptr) {
      continue;  // 类型在目标图中不存在，无候选（类型预剪枝应已跳过，此处兜底）
    }
    for (size_t pos = bucket_watermarks_[i]; pos < bucket->size(); ++pos) {
      const auto t_node = (*bucket)[pos].lock();
      // lock() 为空表示节点已被释放（替换/剪枝移出图且无其他持有者）；
      // 节点存活但已移出图时 owner graph 为 null，同样不属于当前图的有效节点。两者都跳过。
      if ((t_node == nullptr) || (t_node->GetOwnerComputeGraph() == nullptr)) {
        continue;
      }
      if (IsNodeMatchWith(p_output_node, t_node)) {
        MatchCoordinatePtr coordinate = std::make_shared<MatchCoordinate>(t_node, i);
        GE_ASSERT_NOTNULL(coordinate);
        cor_seq.AppendCoordinate(coordinate);
        GELOGD("Got coordinate [%zu][%s][%s]", i, t_node->GetTypePtr(), t_node->GetNamePtr());
      }
    }
    bucket_watermarks_[i] = bucket->size();
  }
  return SUCCESS;
}

inline bool PatternMatcherImpl::ValidateAndCacheBoundary(const MatchResult &match) {
  if (matcher_options_.boundary_validation_count != nullptr) {
    matcher_options_.boundary_validation_count->fetch_add(1U, std::memory_order_relaxed);
  }
  InnerSubgraphBoundary inner_boundary;
  std::string boundary_invalid_reason;
  if (inner_boundary.Init(*(match.ToSubgraphBoundary()), boundary_invalid_reason) != SUCCESS) {
    GELOGW("%s", boundary_invalid_reason.c_str());
    return false;
  }
  // 校验通过后缓存已 Init 的 boundary（含 BFS 收集节点集），供替换链复用
  validated_boundary_ = std::make_shared<const InnerSubgraphBoundary>(std::move(inner_boundary));
  return true;
}

inline bool PatternMatcherImpl::MatchRemainingOutputs(size_t out_idx, MatchResult &match) {
  if (out_idx >= pattern_out_anchors_.size()) {
    // 所有输出均已匹配，校验整体子图边界是否自洽
    const bool boundary_valid = ValidateAndCacheBoundary(match);
    GELOGD("[MATCH]All %zu pattern output(s) assigned, subgraph boundary valid=%d.", pattern_out_anchors_.size(),
           static_cast<int32_t>(boundary_valid));
    return boundary_valid;
  }
  const auto &p_out_anchor = pattern_out_anchors_[out_idx];
  // 本输出锚点所属的 pattern 节点若已在此前输出的匹配中确定映射，则映射到的目标节点是候选序列里
  // 唯一可能通过一致性检查的候选：MatchBranchByOutTensor 处理首个锚点对时即比对已映射节点，
  // 不一致立即返回 false，且失败的尝试只作用于被丢弃的快照、不产生任何副作用。
  // 因此这里直接以已映射节点为候选，跳过必然失败的枚举；快路径失败时不再回退全量枚举，
  // 因为其它候选都会在首个一致性检查处失败，继续枚举只会重复搜索同一棵子树。
  GNode mapped_node;
  if (match.GetMatchedNode(NodeAdapter::Node2GNode(p_out_anchor->GetOwnerNode()), mapped_node) == SUCCESS) {
    const auto mapped_target_node = NodeAdapter::GNode2Node(mapped_node);
    // 已映射节点被移出目标图时等同于候选序列中的 invalid 候选，交由下方全量枚举处理
    if ((mapped_target_node != nullptr) && (mapped_target_node->GetOwnerComputeGraph() != nullptr)) {
      // 与常规候选筛选保持一致：次输出候选桶按算子类型分桶，复用前校验类型。
      // 开启 IR 属性匹配时 IsNodeMatchWith 不比较类型，缺少这次校验会把类型不同的
      // 已映射节点当作次输出命中，与基线候选桶的筛选结果不一致。
      if (GetOpType(mapped_target_node) == GetOpType(p_out_anchor->GetOwnerNode())) {
        MatchResult reused_match = match;
        if (MatchBranchByOutTensor(mapped_target_node, p_out_anchor, reused_match) &&
            MatchRemainingOutputs(out_idx + 1U, reused_match)) {
          match = reused_match;
          GELOGD("[MATCH]Output[%zu] reused already matched node [%s][%s].", out_idx, mapped_target_node->GetNamePtr(),
                 mapped_target_node->GetTypePtr());
          return true;
        }
      }
      // owner 已映射时，其它候选都会在 MatchBranchByOutTensor 的首个一致性检查处失败。
      // 继续全量枚举不会产生新的匹配结果，直接返回可避免重复搜索。
      GELOGD("[MATCH][MISS]Output[%zu] already matched node [%s] inconsistent, skip redundant candidates.", out_idx,
             mapped_target_node->GetNamePtr());
      return false;
    }
  }
  auto &cor_seq = idx_2_coordinate_seqs_[out_idx];
  cor_seq.ResetSlidingCursor();  // 每个主坐标下，次输出都需从头遍历全部候选，避免游标跨主坐标残留导致漏匹配
  GELOGD("[MATCH]Match output[%zu] over %zu candidate(s), sliding cursor reset.", out_idx, cor_seq.Size());
  MatchCoordinatePtr coordinate;
  while ((coordinate = cor_seq.NextMatchCoordinate()) != nullptr) {
    if (!coordinate->IsValid()) {
      GELOGD("[MATCH]Skip invalid candidate for output[%zu] (node already removed from graph).", out_idx);
      continue;
    }
    MatchResult trial_match = match;  // 快照，分支失败时回溯，不污染同层其它候选
    if (MatchBranchByOutTensor(coordinate->node, p_out_anchor, trial_match) &&
        MatchRemainingOutputs(out_idx + 1U, trial_match)) {
      match = trial_match;
      GELOGD("[MATCH]Output[%zu] matched candidate [%s][%s].", out_idx, coordinate->node->GetNamePtr(),
             coordinate->node->GetTypePtr());
      return true;
    }
    GELOGD("[MATCH][MISS]Output[%zu] candidate [%s][%s] inconsistent, try next candidate.", out_idx,
           coordinate->node->GetNamePtr(), coordinate->node->GetTypePtr());
  }
  // 关键：当前层全部候选都无法与已匹配部分一致。返回false让上层回溯，绝不能在此中断整个匹配（旧bug根因）。
  GELOGD("[MATCH][BACKTRACK]Output[%zu] exhausted all %zu candidate(s) with no consistent match, backtrack.", out_idx,
         cor_seq.Size());
  return false;
}

inline bool PatternMatcherImpl::MatchBranchByOutTensor(const NodePtr &t_out_node, const OutDataAnchorPtr &p_out_anchor,
                                                       MatchResult &match_ret) const {
  if (p_out_anchor == nullptr) {
    return false;
  }
  // 这里使用p out anchor 的index来做索引
  const auto t_out_anchor = t_out_node->GetOutDataAnchor(p_out_anchor->GetIdx());
  if (t_out_anchor == nullptr) {
    return false;
  }
  // 首个锚点对的一致性检查是只读的，失败时本次尝试不会写入任何状态，因此提前到备份之前完成，
  // 避免为必然失败的尝试付一次匹配结果深拷贝。循环内对首个锚点对会再检查一次，结论相同。
  GNode matched_out_node;
  if (match_ret.GetMatchedNode(NodeAdapter::Node2GNode(p_out_anchor->GetOwnerNode()), matched_out_node) == SUCCESS) {
    if (NodeAdapter::GNode2Node(matched_out_node) != t_out_node) {
      return false;
    }
  }
  // 本函数为回溯算法中的一次尝试，因此需要将match_ret备份
  MatchResult tmp_match = match_ret;
  std::queue<PDataAnchor2TDataAnchor> node_pairs_queue;
  node_pairs_queue.emplace(p_out_anchor, t_out_anchor);
  while (!node_pairs_queue.empty()) {
    // 按值拷贝队首后再 pop：原实现对 front() 的引用在 pop() 后继续使用属悬垂引用（UB），
    // 逻辑语义不变，拷贝的 shared_ptr 在 pop 前完成引用计数递增，读取安全。
    const PDataAnchor2TDataAnchor p_anchor_2_t_anchor = node_pairs_queue.front();
    node_pairs_queue.pop();
    const auto p_node = p_anchor_2_t_anchor.first->GetOwnerNode();
    const auto t_node = p_anchor_2_t_anchor.second->GetOwnerNode();
    // 若pnode已被匹配过，说明pnode为图中汇点，若与当前匹配不一致，说明本次逆序匹配的match与之前的output
    // tensor的逆序匹配match不是同一个
    GNode matched_node;
    if (tmp_match.GetMatchedNode(NodeAdapter::Node2GNode(p_node), matched_node) == SUCCESS) {
      if (NodeAdapter::GNode2Node(matched_node) != t_node) {
        return false;
      }
    }

    if (!IsNodeMatchWith(p_node, t_node)) {
      GELOGD("[MATCH][MISS] pattern node [%s][%s], target node [%s][%s].", p_node->GetNamePtr(), p_node->GetTypePtr(),
             t_node->GetNamePtr(), t_node->GetTypePtr());
      return false;
    }
    const NodeIo pnode_out_tensor_anchor = ToNodeIo(p_anchor_2_t_anchor.first);
    const NodeIo tnode_out_tensor_anchor = ToNodeIo(p_anchor_2_t_anchor.second);
    GE_ASSERT_SUCCESS(tmp_match.AppendNodeMatchPair(pnode_out_tensor_anchor, tnode_out_tensor_anchor));

    if (IsGraphDataPatternNode(p_node)) {
      GELOGD("[MATCH] pattern node [%s][%s] is pattern input", p_node->GetNamePtr(), p_node->GetTypePtr());
      continue;
    }
    if (!ElectQualifiedInputsCandidate(p_node, t_node, node_pairs_queue)) {
      return false;
    }
  }
  match_ret = tmp_match;
  return true;
}

inline Status PatternMatcherImpl::InitNodeMatchers() {
  data_matcher_ = MakeUnique<DataMatcher>();
  GE_ASSERT_NOTNULL(data_matcher_);
  const_matcher_ = MakeUnique<ConstantMatcher>(config_->IsEnableConstValueMatch(), false);
  GE_ASSERT_NOTNULL(const_matcher_);
  normal_matcher_ = MakeUnique<NormalNodeMatcher>(config_->IsEnableIrAttrMatch());
  GE_ASSERT_NOTNULL(normal_matcher_);
  return SUCCESS;
}

// pattern 侧信息预计算。pattern 节点在 matcher 生命周期内不变，
// 预建类型判定/输入 anchor 序列/Data 标记，匹配热路径查表。
inline void PatternMatcherImpl::PrecalcPatternInfo(const ComputeGraphPtr &pattern_compute_graph) {
  for (const auto &p_node : pattern_compute_graph->GetDirectNode()) {
    // matcher 类型映射（GetNodeMatcher 的 strcmp + IsRealConst 判定结果）
    if (strcmp(p_node->GetTypePtr(), DATA) == 0) {
      p_node_2_matcher_[p_node] = data_matcher_.get();
    } else if (ConstantUtils::IsRealConst(p_node->GetOpDesc())) {
      p_node_2_matcher_[p_node] = const_matcher_.get();
    } else {
      p_node_2_matcher_[p_node] = normal_matcher_.get();
    }
    if (IsGraphData(p_node)) {
      p_graph_data_nodes_.emplace(p_node);
    }
    // 输入 peer out anchor 序列 + IsGraphData 标记（ElectQualifiedInputsCandidate 的 pattern 侧收集）
    std::vector<std::pair<OutDataAnchorPtr, bool>> sorted_inputs;
    const auto p_input_nodes_2_out_anchor = p_node->GetInDataNodesAndAnchors();
    sorted_inputs.reserve(p_input_nodes_2_out_anchor.size());
    for (const auto &input_2_anchor : p_input_nodes_2_out_anchor) {
      const auto p_peer_out_anchor = input_2_anchor.second;
      sorted_inputs.emplace_back(p_peer_out_anchor, IsGraphData(p_peer_out_anchor->GetOwnerNode()));
    }
    p_node_2_sorted_inputs_[p_node] = std::move(sorted_inputs);
  }
}

// 热路径查表：预计算开启且节点在表中时直接取预建 matcher；否则回退原逐次求值
inline const NodeMatcher *PatternMatcherImpl::GetNodeMatcher(const NodePtr &node) const {
  if (!p_node_2_matcher_.empty()) {
    const auto iter = p_node_2_matcher_.find(node);
    if (iter != p_node_2_matcher_.cend()) {
      return iter->second;
    }
  }
  if (strcmp(node->GetTypePtr(), DATA) == 0) {
    return data_matcher_.get();
  }
  if (ConstantUtils::IsRealConst(node->GetOpDesc())) {
    return const_matcher_.get();
  }
  return normal_matcher_.get();
}

inline bool PatternMatcherImpl::IsGraphDataPatternNode(const NodePtr &node) const {
  if (!p_graph_data_nodes_.empty()) {
    return p_graph_data_nodes_.count(node) > 0;
  }
  return IsGraphData(node);
}
}  // namespace fusion
}  // namespace ge
#endif  // COMPILER_GRAPH_FUSION_PATTERN_MATCHER_IMPL_H_
