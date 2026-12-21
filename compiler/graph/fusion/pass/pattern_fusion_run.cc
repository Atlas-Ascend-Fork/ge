/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "graph/fusion/pass/pattern_fusion_run.h"

#include "common/checker.h"
#include "common/plugin/ge_make_unique_util.h"
#include "framework/common/debug/ge_log.h"
#include "ge/fusion/graph_fuse_inspector_utils.h"
#include "ge/fusion/graph_rewriter.h"
#include "ge/fusion/pattern_matcher.h"
#include "ge/fusion/subgraph_boundary.h"
#include "graph/fusion/fusion_pass_internal.h"
#include "graph/fusion/fusion_utils.h"
#include "graph/fusion/pass/pass_fusion_index.h"
#include "graph/fusion/pattern_matcher_impl.h"
#include "graph/utils/graph_utils_ex.h"

namespace ge {
namespace fusion {
namespace {
// 类型预剪枝：取 pattern 全部图输出节点的类型（与匹配侧一致的 GetOpType 归一化，Const ->
// CONSTANT），逐一查询 pass 级索引。多输出 pattern 的完整匹配要求每个输出均有候选，
// 任一输出类型在目标图中不存在即无命中可能，剪枝正确（方向保守，只会不剪不会误剪）。
// 被剪枝跳过的 pattern 不构造 matcher、不做 ValidatePattern、不进入匹配循环，
// 融合统计照常上报（match_times/effect_times 记 0），维测口径不变。
bool IsPatternOutputTypeMissing(const ComputeGraphPtr &pattern_compute_graph, const PassFusionIndex &fusion_index) {
  for (const auto &p_out_anchor : GetAllOutDataAnchors(pattern_compute_graph)) {
    if ((p_out_anchor == nullptr) || (p_out_anchor->GetOwnerNode() == nullptr)) {
      continue;
    }
    if (!fusion_index.HasOpType(GetOpType(p_out_anchor->GetOwnerNode()))) {
      return true;
    }
  }
  return false;
}

// 用户回调兜底：复用的 boundary 节点集与已跳过的融合属性检查都定格在
// MeetRequirements/Replacement 之前，回调若改目标图（契约违反）会使其陈旧，而替换仍会静默
// 继续。节点数比对常开（O(1)，发现增删节点）；IsSupportFuse 复查只在 DEBUG 日志级别执行，
// 用于发现属性/边变化，避免在 release 热路径上重复支付融合属性检查成本。
bool IsTargetGraphChangedByCallbacks(const ComputeGraphPtr &compute_graph, const std::string &pass_name,
                                     size_t nodes_before_callbacks, const std::vector<NodePtr> &boundary_nodes,
                                     const bool recheck_fusion) {
  const auto nodes_after_callbacks = compute_graph->GetDirectNodesSize();
  if (nodes_after_callbacks != nodes_before_callbacks) {
    GELOGE(FAILED,
           "[CallbackGuard] Pass[%s] target graph node count changed across MeetRequirements/Replacement "
           "(%zu -> %zu): the two callbacks must not modify the target graph, otherwise the reused match "
           "boundary and the skipped fuse-support recheck become stale.",
           pass_name.c_str(), nodes_before_callbacks, nodes_after_callbacks);
    return true;
  }
  if (!recheck_fusion) {
    return false;
  }
  std::string unsupported_reason;
  if (!compute_graph->IsSupportFuse(boundary_nodes, unsupported_reason)) {
    GELOGE(FAILED,
           "[CallbackGuard] Pass[%s] matched nodes no longer support fusion after MeetRequirements/Replacement, "
           "reason: %s. The two callbacks must not modify the target graph.",
           pass_name.c_str(), unsupported_reason.c_str());
    return true;
  }
  return false;
}
}  // namespace

Status RunPatternFusion(GraphPtr &graph, CustomPassContext &pass_context,
                        const PatternMatcherConfig &match_config_template, const std::vector<PatternUniqPtr> &patterns,
                        const MeetRequirementsFn &meet_requirements, const ReplacementFn &replacement) {
  GE_ASSERT_NOTNULL(graph);
  bool is_changed = false;
  std::string pass_name = pass_context.GetPassName().GetString();
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  GE_ASSERT_NOTNULL(compute_graph);
  // pass 级索引：RunPatternFusion 入口对目标图构建一次（原始节点顺序，与按图节点顺序扫描一致），
  // pass 内全部 pattern 与全部 MatchNext 共享；替换后经 NotifyGraphAppended 增量追加；
  // Run 结束随本调用栈销毁（索引作用域 = 单 pass 单图）。
  PassFusionIndex fusion_index(compute_graph);
  // 节点数比对常开；IsSupportFuse 复查只在 DEBUG 日志级别启用。
  const bool enable_callback_guard = IsLogEnable(GE_MODULE_NAME, DLOG_DEBUG);
  // 每匹配保留 CanFuse 全量判环，语义不变（单节点集合特判除外）；判环 BFS 的
  // 常量优化见 fusion_utils.cc，不改变判环结果。
  for (size_t pattern_idx = 0U; pattern_idx < patterns.size(); ++pattern_idx) {
    const auto &pattern = patterns[pattern_idx];
    if (pattern == nullptr) {
      GELOGW("Pass[%s] Patterns() returns a null pattern, skip it.", pass_name.c_str());
      continue;
    }
    // pattern 边界：上一轮的 matcher 已随循环体析构，此时没有存活的水位依赖桶内顺序，
    // 可安全地把索引顺序与当前图序对齐，使本轮新建 matcher 的候选序列与全图重扫逐项一致。
    // 仅在上一轮发生过替换时才真正重建。
    fusion_index.ResyncOrderIfNeeded();
    int32_t effect_times = 0;
    int32_t match_times = 0;
    auto pattern_graph = pattern->GetGraph();
    auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern_graph);
    if (pattern_compute_graph == nullptr) {
      GELOGW("Pass[%s] pattern has no compute graph, skip it.", pass_name.c_str());
      continue;
    }
    // 类型预剪枝：pattern 任一输出类型在目标图中不存在时该 pattern 必然 0 命中，直接跳过
    if (IsPatternOutputTypeMissing(pattern_compute_graph, fusion_index)) {
      AscendString pattern_name;
      GE_ASSERT_GRAPH_SUCCESS(pattern_graph.GetName(pattern_name));
      FusionUtils::RecordFusionStatistic(compute_graph->GetSessionID(), to_string(compute_graph->GetGraphID()),
                                         pass_name, match_times, effect_times);
      GELOGD(
          "GraphId[%d], GraphFusionPass[%s]: pattern=%s pruned by type pre-check, matched_times=%d, "
          "effected_times=%d",
          compute_graph->GetGraphID(), pass_name.c_str(), pattern_name.GetString(), match_times, effect_times);
      continue;
    }
    // pattern 侧只读索引只依赖 pattern 自身，在类型预剪枝之后构建：被剪枝的 pattern 不再
    // 付建索引的成本。索引在本次 Run 的线程上构建、随本调用栈销毁，不共享、不加锁；
    // 由 matcher 传给 MatchResult 复用，匹配热路径不查全局表。
    const auto pattern_side_index = BuildPatternSideIndex(*pattern);
    GE_ASSERT_NOTNULL(pattern_side_index);
    auto match_config = std::make_unique<PatternMatcherConfig>(match_config_template);
    // 内部构造路径：直接构造 PatternMatcherImpl 并注入 pass 级索引（非拥有 pattern，
    // 生命周期由本函数的 patterns 容器覆盖），不经对外 PatternMatcher 类，对外类仍保持
    // 每次 MatchNext 全图重扫的行为不变
    PatternMatcherImpl matcher(pattern.get(), compute_graph, std::move(match_config), &fusion_index, MatcherOptions(),
                               pattern_side_index);
    std::unique_ptr<MatchResult> match_result;
    while (match_result = matcher.MatchNext(), match_result != nullptr) {
      match_times++;
      const size_t nodes_before_callbacks = compute_graph->GetDirectNodesSize();
      if (!meet_requirements(match_result)) {
        GELOGD("Match result[%s] does not meet requirements, skip replacement.",
               match_result->ToAscendString().GetString());
        continue;
      }
      AscendString can_fuse_reason;
      if (!GraphFuseInspectorUtils::CanFuse(match_result->GetMatchedNodes(), can_fuse_reason)) {
        const auto *reason = can_fuse_reason.GetString();
        GELOGI("[Replace]Skip to replace match result [%s], reason: %s", match_result->ToAscendString().GetString(),
               reason == nullptr ? "" : reason);
        continue;
      }
      // 复用 matcher 边界校验时已 Init 的 InnerSubgraphBoundary（含 BFS 收集节点集），
      // 贯穿 MarkPassName 与替换入口——消除对同一 boundary 的两次重复 Init/重收集。
      // 前提：MeetRequirements/Replacement 只读目标图（见 ReplaceSubgraphWithValidatedBoundary
      // 的调用约束）；回调若改图，此处复用的节点集与已跳过的 IsSupportFuse 结论都会陈旧
      const auto validated_boundary = matcher.TakeValidatedBoundary();
      GE_ASSERT_NOTNULL(validated_boundary);
      auto replacement_graph = replacement(match_result);
      GE_ASSERT_NOTNULL(replacement_graph);
      if (IsTargetGraphChangedByCallbacks(compute_graph, pass_name, nodes_before_callbacks,
                                          validated_boundary->GetNodes(), enable_callback_guard)) {
        return FAILED;
      }
      if (FusionUtils::MarkPassNameOnReplacementNodes(replacement_graph, validated_boundary->GetNodes(), pass_name) !=
          SUCCESS) {
        GELOGW("Failed to mark pass name[%s] on replacement for match[%s], origin pass tracking may be incomplete.",
               pass_name.c_str(), match_result->ToAscendString().GetString());
      }
      // 内部替换入口，替换成功后经出参返回实际移入目标图的新节点（按插入顺序），
      // 随后通知索引增量追加，
      // 本 pattern 的后续 MatchNext 只需对新节点做候选收集；下一个 pattern 起点再按当前
      // 图序重建索引，两种顺序下候选序列都与全图重扫一致。
      // 复用已验证 boundary 且跳过 IsSupportFuse 重复检查（外层 CanFuse 已检，语义不变）；
      // 替换图以右值交出所有权：能免拷贝时其节点直接移入目标图，省去逐节点深拷贝
      std::vector<NodePtr> appended_nodes;
      if (ReplaceSubgraphWithValidatedBoundary(*validated_boundary, std::move(*replacement_graph), appended_nodes) !=
          SUCCESS) {
        AscendString replacement_name;
        GE_ASSERT_GRAPH_SUCCESS(replacement_graph->GetName(replacement_name));
        GELOGE(FAILED, "Failed to replace %s to %s", match_result->ToAscendString().GetString(),
               replacement_name.GetString());
        return FAILED;
      }
      fusion_index.NotifyGraphAppended(appended_nodes);
      if (!is_changed) {
        is_changed = true;
      }
      GELOGI("Replace [%s] to [%s] success", match_result->ToAscendString().GetString(),
             FusionUtils::ToString(replacement_graph).c_str());
      effect_times++;
    }
    AscendString pattern_name;
    GE_ASSERT_GRAPH_SUCCESS(pattern_graph.GetName(pattern_name));
    FusionUtils::RecordFusionStatistic(compute_graph->GetSessionID(), to_string(compute_graph->GetGraphID()), pass_name,
                                       match_times, effect_times);
    GELOGD("GraphId[%d], GraphFusionPass[%s]: pattern=%s, matched_times=%d, effected_times=%d",
           compute_graph->GetGraphID(), pass_name.c_str(), pattern_name.GetString(), match_times, effect_times);
  }
  // 事后兜底（仅 DEBUG 日志级别）：前置 CanFuse（内含 WillCauseCycleIfFuse 局部判环）万一漏网，这里复用
  // TopologicalSorting 做全图判环（有环返回非 success），把成环的融合就地拦下并定位到 pass，
  // 避免带环图流到下游 pass 触发远端 core。release 下不执行，无开销。
  if (is_changed && IsLogEnable(GE_MODULE_NAME, DLOG_DEBUG)) {
    const auto debug_compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
    if ((debug_compute_graph != nullptr) && (debug_compute_graph->TopologicalSorting() != GRAPH_SUCCESS)) {
      GELOGE(FAILED, "[CycleGuard] Pass[%s] produced a cyclic graph after fusion.", pass_name.c_str());
      return FAILED;
    }
  }
  return is_changed ? SUCCESS : NOT_CHANGED;
}
}  // namespace fusion
}  // namespace ge
