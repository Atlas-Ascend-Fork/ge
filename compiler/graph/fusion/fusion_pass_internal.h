/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef COMPILER_GRAPH_FUSION_FUSION_PASS_INTERNAL_H_
#define COMPILER_GRAPH_FUSION_FUSION_PASS_INTERNAL_H_

#include <vector>

#include "ge/fusion/subgraph_boundary.h"
#include "graph/ascend_string.h"
#include "graph/graph.h"
#include "graph/node.h"
#include "graph/fusion/fusion_utils.h"

namespace ge {
namespace fusion {
// 编译器内部接口（声明归属 fusion_pass_internal.h，实现于 graph_rewriter.cc）。
// 对外 inc/external/ge/fusion/ 头文件不动。

// 替换出参：与 SubgraphRewriter::Replace（无 ctx 重载）行为完全一致，区别仅在替换成功后
// 经 appended_nodes 返回实际移入目标图的 replacement 节点列表（按 GetDirectNode() 顺序收集的
// 非 Data/NetOutput 节点，与 MoveNodesToGraphAfterTargetNode 插入目标图的顺序一致），供
// RunPatternFusion 通知 pass 级索引增量维护（NotifyGraphAppended）。
Status ReplaceSubgraphAndReport(const SubgraphBoundary &subgraph, const Graph &replacement,
                                std::vector<NodePtr> &appended_nodes);
// 右值重载：调用方交出 replacement 的所有权，Replace 内部能免拷贝时直接把其中的节点移入目标图
// （否则仍先 CopyComputeGraph）；appended_nodes 契约同上，内容即被移入目标图的源节点。
Status ReplaceSubgraphAndReport(const SubgraphBoundary &subgraph, Graph &&replacement,
                                std::vector<NodePtr> &appended_nodes);

// 替换链复用已验证 boundary——调用方（RunPatternFusion）持有 matcher 边界校验时
// 已 Init 好的 InnerSubgraphBoundary（含 BFS 收集节点集），本入口直接复用，不再对
// SubgraphBoundary 重复 Init/重收集；且 IsSupportFuse 属性检查跳过——调用方外层
// GraphFuseInspectorUtils::CanFuse 已对同一匹配执行过完整检查（语义不变，消除重复）。
// 注意：经本入口替换必须保证 (1) inner_boundary 为本次匹配校验通过的实例；(2) 调用方已做
// CanFuse 预检；(3) 边界校验与 CanFuse 之后、进入本入口之前无人改动目标图——boundary 的
// BFS 节点集与 CanFuse 的属性结论都在那两个时点定格，中途改图会使其陈旧。原实现在 Replace
// 内重新 Init boundary 并重跑 IsSupportFuse，对"用户回调改目标图"的容忍窗口更大；本入口以
// 复用换性能，前提是 MeetRequirements/Replacement 只读目标图（二者定位分别为匹配结果过滤器
// 与替换图构造器，MatchResult 未提供改图接口，但经 GetMatchedNodes/GetCapturedTensor 取到的
// GNode 可解出真实节点，类型层面并不禁止改图，故此前提为契约约定而非强制约束）。
// 对外 SubgraphRewriter::Replace 直调路径不受影响（仍走兜底检查）。
// replacement 为右值：调用方（RunPatternFusion 持有的 replacement 回调产物）交出所有权，替换后不再
// 使用该图；本入口在能免拷贝时直接把其中的节点移入目标图，否则回退 CopyComputeGraph。
// @note 失败路径上 replacement 可能已被部分消费（部分节点已移入目标图），与拷贝路径下用户图
// 保持原样不同；调用方须按「替换失败即丢弃 replacement」使用。
Status ReplaceSubgraphWithValidatedBoundary(const InnerSubgraphBoundary &inner_boundary, Graph &&replacement,
                                            std::vector<NodePtr> &appended_nodes);
// 离线复算「被融合子图中出数据边已全部断开、因而需要被剪除的节点」及其剪除顺序，
// 与替换链里实际执行剪除的双重循环逐语句同构，只把「读图取出数据边数」换成
// 「读内存里的边计数」，全程不访问也不修改图。
std::vector<NodePtr> CalcFusedNodePruneOrder(const std::vector<NodePtr> &subgraph_nodes);
}  // namespace fusion
}  // namespace ge
#endif  // COMPILER_GRAPH_FUSION_FUSION_PASS_INTERNAL_H_
