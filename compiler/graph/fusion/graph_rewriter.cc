/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "ge/fusion/graph_rewriter.h"
#include "graph/fusion/fusion_pass_internal.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/op_type_utils.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/ir_definitions_recover.h"
#include "register/graph_optimizer/fusion_common/graph_pass_util.h"
#include "ge/fusion/graph_fuse_inspector_utils.h"
#include "common/checker.h"
#include "common/util/mem_utils.h"
#include "common/framework_types_internal.h"
#include <algorithm>
#include <queue>
#include "fusion_utils.h"
#include "graph_metadef/common/ge_common/util.h"

namespace ge {
namespace fusion {
namespace {
constexpr int32_t kDataOutAnchorIdx = 0U;
std::vector<OutDataAnchorPtr> GetAllOutDataAnchors(const ComputeGraphPtr &compute_graph) {
  std::vector<OutDataAnchorPtr> output_anchors;
  for (const auto &node : compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), NETOUTPUT) != 0) {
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

// 替换图存在没有生产者的输出（NetOutput 的某路输入未连接）。同一张替换图被重复传入时就会如此：
// 其中的节点在上一次替换中已移入目标图，与 NetOutput 之间的边也已断开
bool HasOutputWithoutProducer(const std::vector<OutDataAnchorPtr> &output_anchors) {
  return std::find(output_anchors.cbegin(), output_anchors.cend(), nullptr) != output_anchors.cend();
}

std::vector<NodePtr> CollectNodes(const ComputeGraphPtr &replacement) {
  std::vector<NodePtr> all_nodes_except_io;
  for (const auto &node : replacement->GetDirectNode()) {
    if (OpTypeUtils::IsDataNode(node->GetTypePtr()) || (strcmp(node->GetTypePtr(), NETOUTPUT) == 0)) {
      continue;
    }
    all_nodes_except_io.emplace_back(node);
  }
  return all_nodes_except_io;
}

// 实际会被 GraphUtils::MoveNodesToGraphAfterTargetNode 移入目标图的 replacement 节点，
// 过滤判据与其严格一致（仅排除 Data/NetOutput），遍历顺序 = GetDirectNode() 序 = 目标图插入序。
// 不能复用 CollectNodes：其 OpTypeUtils::IsDataNode 判据还排除 RefData/AIPPData/AnnData，
// 而这三种类型会被 MoveNodesToGraphAfterTargetNode 移入目标图——用 CollectNodes 收集会漏掉
// 这些新节点，使 pass 级索引的增量候选少于全图重扫的结果。
std::vector<NodePtr> CollectMovedNodes(const ComputeGraphPtr &replacement) {
  std::vector<NodePtr> moved_nodes;
  for (const auto &node : replacement->GetDirectNode()) {
    if ((strcmp(node->GetTypePtr(), DATA) == 0) || (strcmp(node->GetTypePtr(), NETOUTPUT) == 0)) {
      continue;
    }
    moved_nodes.emplace_back(node);
  }
  return moved_nodes;
}

// 替换图能否免拷贝直接移入目标图：只有会被移入的节点（非 Data/NetOutput）全部能被 CopyOpDesc
// 无损克隆时，移入源节点才与「先拷贝再移入拷贝节点」在目标图上等价；替换图自带的子图
// 也会被整体挂到根图，与按节点引用深拷贝子图不是同一批对象，同样回退。
bool CanMoveReplacementWithoutCopy(const ComputeGraphPtr &replacement) {
  if (!replacement->GetAllSubgraphs().empty()) {
    return false;
  }
  for (const auto &node : replacement->GetDirectNode()) {
    if ((strcmp(node->GetTypePtr(), DATA) == 0) || (strcmp(node->GetTypePtr(), NETOUTPUT) == 0)) {
      continue;
    }
    if (!GraphUtils::IsOpDescLosslessCloneable(node->GetOpDesc())) {
      return false;
    }
  }
  return true;
}

// 准备真正交给 ReplaceSubgraph 就地改写的替换图。take_ownership 为 true（右值/内部入口，调用方
// 替换后除只读名称/日志外不再使用该图）时能免拷贝就直接沿用源图，否则回退全量拷贝；为 false
// （左值入口，调用方返回后可能继续使用自己的图）时始终拷贝，行为与原实现一致。
graphStatus PrepareReplacement(const ComputeGraphPtr &replacement_compute_graph, const bool take_ownership,
                               ComputeGraphPtr &replacement_to_move) {
  if (take_ownership && CanMoveReplacementWithoutCopy(replacement_compute_graph)) {
    replacement_to_move = replacement_compute_graph;
    return GRAPH_SUCCESS;
  }
  replacement_to_move = MakeShared<ComputeGraph>("replacement");
  GE_ASSERT_NOTNULL(replacement_to_move);
  return GraphUtils::CopyComputeGraph(replacement_compute_graph, replacement_to_move);
}

// 免拷贝路径专用：移入目标图的节点与替换图自己的 Data/NetOutput 之间的边不随节点移入。
// 拷贝路径下这些边随 backup 析构一起断开；直接沿用源节点时替换图由调用方持有、析构时机不确定，
// 故在替换收尾时显式断开仍然跨图的边，使返回时的目标图与拷贝路径完全一致。
void UnlinkEdgesLeftInReplacement(const ComputeGraphPtr &replacement) {
  for (const auto &node : replacement->GetDirectNode()) {
    if ((strcmp(node->GetTypePtr(), DATA) == 0) || (strcmp(node->GetTypePtr(), NETOUTPUT) == 0)) {
      continue;
    }
    const auto owner = node->GetOwnerComputeGraph();
    const auto is_foreign = [&owner](const NodePtr &peer_node) {
      return (peer_node == nullptr) || (peer_node->GetOwnerComputeGraph() != owner);
    };
    // 数据锚点与控制锚点可以混连（OutDataAnchor -> InControlAnchor、
    // OutControlAnchor -> InDataAnchor），因此不能只遍历同类型对端。
    for (const auto &in_anchor : node->GetAllInAnchors()) {
      for (const auto &peer : in_anchor->GetPeerAnchors()) {
        if (is_foreign(peer->GetOwnerNode())) {
          (void)GraphUtils::RemoveEdge(peer, in_anchor);
        }
      }
    }
    for (const auto &out_anchor : node->GetAllOutAnchors()) {
      for (const auto &peer : out_anchor->GetPeerAnchors()) {
        if (is_foreign(peer->GetOwnerNode())) {
          (void)GraphUtils::RemoveEdge(out_anchor, peer);
        }
      }
    }
  }
}

std::vector<GNode> ToGNodes(const std::vector<NodePtr> &nodes) {
  std::vector<GNode> gnodes;
  gnodes.reserve(nodes.size());
  for (const auto &node : nodes) {
    gnodes.emplace_back(NodeAdapter::Node2GNode(node));
  }
  return gnodes;
}

Status CollectIO(const ComputeGraphPtr &replacement, std::map<int32_t, NodePtr> &index_2_data_node,
                 std::map<int32_t, OutDataAnchorPtr> &idx_2_out_anchor) {
  for (const auto &node : replacement->GetDirectNode()) {
    if (OpTypeUtils::IsDataNode(node->GetTypePtr())) {
      int32_t index = 0;
      AttrUtils::GetInt(node->GetOpDesc(), ATTR_NAME_INDEX, index);
      GE_ASSERT_TRUE(index >= 0);
      index_2_data_node[index] = node;
    } else if (strcmp(node->GetTypePtr(), NETOUTPUT) == 0) {
      for (const auto in_anchor : node->GetAllInDataAnchorsPtr()) {
        if (in_anchor == nullptr) {
          continue;
        }
        idx_2_out_anchor[in_anchor->GetIdx()] = in_anchor->GetPeerOutAnchor();
      }
    }
  }
  return SUCCESS;
}

Status RecordOriginOpName(const std::vector<NodePtr> &nodes_before_fusion,
                          const std::vector<NodePtr> &replacement_nodes) {
  for (const auto &node : replacement_nodes) {
    fe::GraphPassUtil::RecordOriginalNames(nodes_before_fusion, node);
  }
  return SUCCESS;
}

Status InheritedOriginAttrAndOpName(const InnerSubgraphBoundary &subgraph,
                                    const std::vector<NodePtr> &replacement_nodes) {
  const auto &nodes_before_fusion = subgraph.GetNodes();
  RecordOriginOpName(nodes_before_fusion, replacement_nodes);

  // todo need to replace with attr register mechanism
  fe::GraphPassUtil::InheritAttrFromOriNodes(nodes_before_fusion, replacement_nodes);

  auto tmp_opdesc = MakeShared<OpDesc>();
  GE_ASSERT_NOTNULL(tmp_opdesc);
  auto target_graph = subgraph.GetOwnerGraph();
  GE_ASSERT_NOTNULL(target_graph);
  // 几步属性继承都是纯计算，不依赖临时节点已在图中：直接算进 tmp_opdesc，不再把临时节点插进目标图再删掉。
  // IsSupportFuse 的硬失败语义由 InheritAttrsFromOriginNodes 原样保留（非 SUCCESS 即整个替换 FAILED）
  GE_ASSERT_SUCCESS(GraphUtils::InheritAttrsFromOriginNodes(nodes_before_fusion, {tmp_opdesc}));

  const auto all_attrs = tmp_opdesc->GetAllAttrs();
  for (const auto &node : replacement_nodes) {
    for (const auto &attr : all_attrs) {
      GE_ASSERT_SUCCESS(node->GetOpDesc()->TrySetAttr(attr.first, attr.second));
    }
  }
  return SUCCESS;
}

constexpr char kReplacementOriginStart[] = "_replacement_origin_start";
constexpr char kReplacementOriginEnd[] = "_replacement_origin_end";

// 被替换子图边界后缀（_start_<首节点名>_end_<尾节点名>）：子图内无前驱者为首、无后继者为尾（多个时按 OpDesc id 取
// 最前/最后者）；上轮替换产生的节点沿用其记录的原始边界名，避免级联替换时名字嵌套增长。
Status GetSubgraphBoundarySuffix(const std::vector<NodePtr> &subgraph_nodes, std::string &suffix,
                                 std::string &origin_first, std::string &origin_last) {
  suffix.clear();
  origin_first.clear();
  origin_last.clear();
  std::set<Node *> subgraph_node_set;
  for (const auto &node : subgraph_nodes) {
    (void)subgraph_node_set.insert(node.get());
  }
  NodePtr subgraph_first_node = nullptr;
  NodePtr subgraph_last_node = nullptr;
  int64_t subgraph_first_id = 0;
  int64_t subgraph_last_id = 0;
  for (const auto &node : subgraph_nodes) {
    bool has_inner_input = false;
    bool has_inner_output = false;
    for (const auto &in_node : node->GetInDataNodes()) {
      has_inner_input = has_inner_input || (subgraph_node_set.count(in_node.get()) != 0U);
    }
    for (const auto &out_node : node->GetOutDataNodesPtr()) {
      has_inner_output = has_inner_output || (subgraph_node_set.count(out_node) != 0U);
    }
    const auto op_desc = node->GetOpDescBarePtr();
    GE_ASSERT_NOTNULL(op_desc);
    const int64_t topo_id = op_desc->GetId();
    if (!has_inner_input && ((subgraph_first_node == nullptr) || (topo_id < subgraph_first_id))) {
      subgraph_first_id = topo_id;
      subgraph_first_node = node;
    }
    if (!has_inner_output && ((subgraph_last_node == nullptr) || (topo_id > subgraph_last_id))) {
      subgraph_last_id = topo_id;
      subgraph_last_node = node;
    }
  }
  if ((subgraph_first_node == nullptr) || (subgraph_last_node == nullptr)) {
    return SUCCESS;
  }
  std::string recorded_name;
  origin_first = subgraph_first_node->GetName();
  if (AttrUtils::GetStr(subgraph_first_node->GetOpDesc(), kReplacementOriginStart, recorded_name)) {
    origin_first = recorded_name;
  }
  origin_last = subgraph_last_node->GetName();
  if (AttrUtils::GetStr(subgraph_last_node->GetOpDesc(), kReplacementOriginEnd, recorded_name)) {
    origin_last = recorded_name;
  }
  suffix = "_start_" + origin_first + "_end_" + origin_last;
  return SUCCESS;
}

// 替换图节点入图命名：拼接被替换子图首尾节点名后缀（原名_start_<首>_end_<尾>，参考 SuperKernel 拼接规则）；
// 撞名或空名时追加计数兜底（拼接名_<count>、node 基名）保证全图节点名唯一。
Status MakeSureReplacementNodeNameUnique(const ComputeGraphPtr &target_graph, const ComputeGraphPtr &replacement,
                                         const std::vector<NodePtr> &subgraph_nodes) {
  thread_local int64_t node_count = 0;
  std::unordered_set<std::string> used_names;
  used_names.reserve(target_graph->GetDirectNodesSize());
  for (const auto &node : target_graph->GetDirectNode()) {
    used_names.insert(node->GetNamePtr());
  }
  std::string subgraph_name_suffix;
  std::string origin_first;
  std::string origin_last;
  GE_ASSERT_SUCCESS(GetSubgraphBoundarySuffix(subgraph_nodes, subgraph_name_suffix, origin_first, origin_last));
  for (const auto &node : replacement->GetDirectNode()) {
    if (OpTypeUtils::IsDataNode(node->GetTypePtr()) || (strcmp(node->GetTypePtr(), NETOUTPUT) == 0)) {
      continue;
    }
    std::string base_name = node->GetName();
    if (base_name.empty()) {
      base_name = "node";
    }
    auto name = base_name + subgraph_name_suffix;
    if (used_names.count(name) != 0U) {
      do {
        name = base_name + subgraph_name_suffix + "_" + to_string(node_count++);
      } while (used_names.count(name) != 0U);
      if (base_name != "node") {
        GELOGW(
            "[REPLACE][NAME_FALLBACK] node name [%s] with subgraph boundary suffix [%s] conflicts with existing node "
            "in graph [%s], fallback to [%s] to keep uniqueness, rename the node in replacement to avoid fallback.",
            base_name.c_str(), subgraph_name_suffix.c_str(), target_graph->GetName().c_str(), name.c_str());
      }
    }
    node->GetOpDesc()->SetName(name);
    if (!subgraph_name_suffix.empty()) {
      // 记录原始边界名，供后续轮次替换本节点时沿用
      (void)AttrUtils::SetStr(node->GetOpDesc(), kReplacementOriginStart, origin_first);
      (void)AttrUtils::SetStr(node->GetOpDesc(), kReplacementOriginEnd, origin_last);
    }
    (void)used_names.insert(name);
  }
  return SUCCESS;
}

bool IsReplacementValid(const ComputeGraphPtr &replace_compute_graph, const SubgraphBoundary &boundary,
                        std::stringstream &invalid_reason) {
  size_t replace_input_size = 0U;
  for (const auto &node : replace_compute_graph->GetDirectNode()) {
    if (OpTypeUtils::IsDataNode(node->GetTypePtr())) {
      replace_input_size++;
    }
  }
  std::vector<SubgraphInput> all_inputs_of_subgraph;
  GE_ASSERT_SUCCESS(boundary.GetAllInputs(all_inputs_of_subgraph));
  if (replace_input_size != all_inputs_of_subgraph.size()) {
    invalid_reason << "Replacement input size: " << replace_input_size
                   << " not equal with Boundary input size: " << all_inputs_of_subgraph.size();
    return false;
  }

  std::vector<SubgraphOutput> all_outputs_of_subgraph;
  GE_ASSERT_SUCCESS(boundary.GetAllOutputs(all_outputs_of_subgraph));
  auto output_anchors = GetAllOutDataAnchors(replace_compute_graph);
  if (HasOutputWithoutProducer(output_anchors)) {
    invalid_reason << "Replacement has an output without producer, it can not be used as a replacement more than "
                      "once.";
    return false;
  }
  if (output_anchors.size() != all_outputs_of_subgraph.size()) {
    invalid_reason << "Replacement output size: " << output_anchors.size()
                   << " not equal with Boundary output size: " << all_outputs_of_subgraph.size();
    return false;
  }

  if (replace_compute_graph->TopologicalSorting() != SUCCESS) {
    invalid_reason << "Failed to topo sorting, There may exist cycle on replacement graph.";
    return false;
  }
  return true;
};

Status PruneUnusedNodes(const ComputeGraphPtr &target_graph, const std::vector<NodePtr> &subgraph_nodes) {
  const auto prune_order = CalcFusedNodePruneOrder(subgraph_nodes);
  if (prune_order.empty()) {
    return SUCCESS;
  }
  // 按 prune_order 逐节点做与原实现相同的隔离、删除、清 owner、日志四步，
  // 区别只在节点表定位由「每节点一次全表查找」改为「进入时一次遍历缓存迭代器」
  GE_ASSERT_SUCCESS(
      GraphUtils::IsolateAndRemoveNodesWithoutRelink(target_graph, prune_order, [&target_graph](const NodePtr &node) {
        GELOGI("[REPLACE]Remove node [%s][%s] from graph [%s] success", node->GetNamePtr(), node->GetTypePtr(),
               target_graph->GetName().c_str());
        return GRAPH_SUCCESS;
      }));
  return SUCCESS;
}

Status RelinkSubgraphIO(const InnerSubgraphBoundary &subgraph, const std::map<int32_t, NodePtr> &r_index_2_data_node,
                        const std::map<int32_t, OutDataAnchorPtr> &r_index_2_output_data_anchor) {
  GE_ASSERT_TRUE(r_index_2_data_node.size() == subgraph.GetInputNum());
  for (const auto &idx_2_data : r_index_2_data_node) {
    const auto input_index = idx_2_data.first;
    const auto replace_data_node = idx_2_data.second;
    const auto &producer_out_data_anchor = subgraph.GetInputProducerOutAnchor(input_index);
    GE_ASSERT_NOTNULL(producer_out_data_anchor);
    const auto producer_owner_node = producer_out_data_anchor->GetOwnerNode();
    std::vector<int32_t> producer_node_output_map(producer_owner_node->GetAllOutDataAnchorsSize(), -1);
    producer_node_output_map[producer_out_data_anchor->GetIdx()] = kDataOutAnchorIdx;
    GE_ASSERT_SUCCESS(
        GraphUtils::ReplaceNodeDataAnchors(producer_owner_node, replace_data_node, {}, producer_node_output_map),
        "Failed to replace node data anchors from [%s][%s] to [%s][%s]", replace_data_node->GetNamePtr(),
        replace_data_node->GetTypePtr(), producer_owner_node->GetNamePtr(), producer_owner_node->GetTypePtr());
  }
  // replacement outputs re connection
  GE_ASSERT_TRUE(r_index_2_output_data_anchor.size() == subgraph.GetOutputNum());
  for (const auto &idx_2_out_anchor : r_index_2_output_data_anchor) {
    const auto output_index = idx_2_out_anchor.first;
    const auto r_output_data_anchor = idx_2_out_anchor.second;
    const auto t_output_data_anchor = subgraph.GetOutputOutAnchor(output_index);
    const auto r_output_owner_node = r_output_data_anchor->GetOwnerNode();
    if (OpTypeUtils::IsDataNode(r_output_owner_node->GetTypePtr())) {
      int64_t input_index = -1;
      (void)AttrUtils::GetInt(r_output_owner_node->GetOpDesc(), ATTR_NAME_INDEX, input_index);
      GE_ASSERT_TRUE(input_index != -1, "Invalid input node of replacement graph which is without index attr");
      auto input_producer_out_anchor = subgraph.GetInputProducerOutAnchor(input_index);
      GE_ASSERT_NOTNULL(input_producer_out_anchor, "Failed to get input producer by input index: %ld", input_index);
      auto peer_in_anchors = t_output_data_anchor->GetPeerInDataAnchors();
      for (const auto &peer_in_anchor : peer_in_anchors) {
        GE_ASSERT_SUCCESS(GraphUtils::RemoveEdge(t_output_data_anchor, peer_in_anchor));
        GE_ASSERT_SUCCESS(GraphUtils::AddEdge(input_producer_out_anchor, peer_in_anchor));
      }
    } else {
      std::vector<int32_t> r_node_output_map(r_output_owner_node->GetAllOutDataAnchorsSize(), -1);
      r_node_output_map[r_output_data_anchor->GetIdx()] = t_output_data_anchor->GetIdx();
      GE_ASSERT_SUCCESS(GraphUtils::ReplaceNodeDataAnchors(r_output_owner_node, t_output_data_anchor->GetOwnerNode(),
                                                           {}, r_node_output_map),
                        "Failed to replace node data anchors from [%s][%s] to [%s][%s]",
                        t_output_data_anchor->GetOwnerNode()->GetNamePtr(),
                        t_output_data_anchor->GetOwnerNode()->GetTypePtr(), r_output_owner_node->GetNamePtr(),
                        r_output_owner_node->GetTypePtr());
    }
  }
  return SUCCESS;
}

Status ReplaceSubgraph(const ComputeGraphPtr &target_graph, const InnerSubgraphBoundary &subgraph,
                       const ComputeGraphPtr &replacement, const std::vector<GNode> *nodes_before_fuse = nullptr,
                       CustomPassContext *ctx = nullptr, std::vector<NodePtr> *appended_nodes_out = nullptr,
                       const bool skip_support_fuse_check = false, const bool replacement_is_source = false) {
  // skip_support_fuse_check=true 时跳过——调用方外层 CanFuse 已对同一匹配执行过完整
  // IsSupportFuse 检查（语义不变，消除重复）；对外 SubgraphRewriter::Replace 直调路径
  // 保持兜底检查不变（skip=false 默认值）。
  if (!skip_support_fuse_check) {
    std::string unsupport_fuse_reason;
    // todo check subgraph is valid
    GE_ASSERT_TRUE(target_graph->IsSupportFuse(subgraph.GetNodes(), unsupport_fuse_reason),
                   unsupport_fuse_reason.c_str());
  }

  const std::vector<NodePtr> r_nodes_except_io = CollectNodes(replacement);
  GE_ASSERT_SUCCESS(InheritedOriginAttrAndOpName(subgraph, r_nodes_except_io));
  GE_ASSERT_SUCCESS(MakeSureReplacementNodeNameUnique(target_graph, replacement, subgraph.GetNodes()));

  std::map<int32_t, NodePtr> r_index_2_data_node;
  std::map<int32_t, OutDataAnchorPtr> r_index_2_output_data_anchor;
  GE_ASSERT_SUCCESS(CollectIO(replacement, r_index_2_data_node, r_index_2_output_data_anchor));

  // backup 拷贝中实际移入目标图的节点列表（与 MoveNodesToGraphAfterTargetNode 插入顺序一致），
  // 经出参返回供 pass 级索引增量维护；为 null 时行为与原实现完全一致。
  // 收集必须在节点移入目标图之前（移入后节点归属已改为目标图），但写入出参推迟到全部
  // 可失败步骤之后——中途失败时不返回"未真正移入目标图的节点"，与出参契约一致。
  std::vector<NodePtr> moved_nodes;
  if (appended_nodes_out != nullptr) {
    moved_nodes = CollectMovedNodes(replacement);
  }
  const auto &subgraph_nodes = subgraph.GetNodes();
  GE_ASSERT_SUCCESS(GraphUtils::MoveNodesToGraphAfterTargetNode(target_graph, subgraph_nodes.front(), replacement));

  // todo cycle search on replacement
  GE_ASSERT_SUCCESS(RelinkSubgraphIO(subgraph, r_index_2_data_node, r_index_2_output_data_anchor));

  if ((nodes_before_fuse != nullptr) && (ctx != nullptr)) {
    const auto nodes_after_fuse = ToGNodes(r_nodes_except_io);
    GE_ASSERT_SUCCESS(GraphFuseInspectorUtils::ReportFuse(*nodes_before_fuse, nodes_after_fuse, *ctx));
  }

  // mv all ctrl from match to replacement io boundary, after that still need cycle search?
  if (!r_nodes_except_io.empty()) {
    GE_ASSERT_SUCCESS(GraphUtils::InheritExecutionOrder(r_nodes_except_io, subgraph_nodes, target_graph));
  }
  // isolate and remove node in match
  GE_ASSERT_SUCCESS(PruneUnusedNodes(target_graph, subgraph_nodes));
  if (replacement_is_source) {
    UnlinkEdgesLeftInReplacement(replacement);
  }
  if (appended_nodes_out != nullptr) {
    *appended_nodes_out = std::move(moved_nodes);
  }
  return SUCCESS;
};
}  // namespace

// 离线复算被融合节点的删除顺序：与 PruneUnusedNodes 原有的「多轮全量扫描」双重循环逐语句同构，
// 只把「读图取出数据边数」换成「读内存里的边计数」，全程不访问也不修改图。
// 出数据边按「锚点-对端锚点」的边实例计数（与 Node::GetOutDataNodesSize 的实现同口径），
// 重复边与自环都按实际条数登记，避免「一次减到 0」的误判；自环节点的出度永不归零，
// 因此永远不会进入删除集，与原实现一致。
std::vector<NodePtr> CalcFusedNodePruneOrder(const std::vector<NodePtr> &subgraph_nodes) {
  // 候选节点按下标编号。node_index 只用于「是否在候选集内」与「取候选下标」，不参与任何遍历与
  // 输出顺序；出数据边与反向边都用连续数组承载，避免逐后继一个哈希桶的分配
  std::unordered_map<const Node *, uint32_t> node_index;
  node_index.reserve(subgraph_nodes.size());
  std::vector<const Node *> index_2_node;
  index_2_node.reserve(subgraph_nodes.size());
  for (const auto &node : subgraph_nodes) {
    if (node == nullptr) {
      continue;
    }
    if (node_index.emplace(node.get(), static_cast<uint32_t>(index_2_node.size())).second) {
      index_2_node.emplace_back(node.get());
    }
  }
  const auto candidate_num = static_cast<uint32_t>(index_2_node.size());
  std::vector<uint32_t> remaining_out_edges(candidate_num, 0U);
  // reverse_data_preds[后继下标] = 指向它的前驱下标，每条边实例登记一次，
  // 因此重复边与自环都按实际条数登记，避免「一次减到 0」的误判
  std::vector<std::vector<uint32_t>> reverse_data_preds(candidate_num);
  std::vector<InDataAnchor *> peer_in_anchors;
  for (uint32_t pred_index = 0U; pred_index < candidate_num; ++pred_index) {
    const auto *pred_node = index_2_node[pred_index];
    remaining_out_edges[pred_index] = pred_node->GetOutDataNodesSize();
    for (const auto &out_anchor : pred_node->GetAllOutDataAnchorsPtr()) {
      if (out_anchor == nullptr) {
        continue;
      }
      peer_in_anchors.clear();
      out_anchor->GetPeerInDataAnchorsPtr(peer_in_anchors);
      for (const auto *peer_in_anchor : peer_in_anchors) {
        if (peer_in_anchor == nullptr) {
          continue;
        }
        const auto *succ_node = peer_in_anchor->GetOwnerNodeBarePtr();
        if (succ_node == nullptr) {
          continue;
        }
        const auto succ_iter = node_index.find(succ_node);
        if (succ_iter == node_index.end()) {
          continue;
        }
        reverse_data_preds[succ_iter->second].emplace_back(pred_index);
      }
    }
  }
  std::vector<NodePtr> prune_order;
  std::vector<char> removed_flags(candidate_num, 0);
  bool removed_in_this_round = true;
  while (removed_in_this_round) {
    removed_in_this_round = false;
    for (const auto &node : subgraph_nodes) {
      if (node == nullptr) {
        continue;
      }
      const auto index_iter = node_index.find(node.get());
      if (index_iter == node_index.end()) {
        continue;
      }
      const auto index = index_iter->second;
      if ((remaining_out_edges[index] != 0U) || (removed_flags[index] != 0)) {
        continue;
      }
      removed_flags[index] = 1;
      prune_order.emplace_back(node);
      for (const auto pred_index : reverse_data_preds[index]) {
        if (remaining_out_edges[pred_index] > 0U) {
          remaining_out_edges[pred_index]--;
        }
      }
      removed_in_this_round = true;
    }
  }
  return prune_order;
}

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, const Graph &replacement) {
  std::vector<NodePtr> appended_nodes;
  return ReplaceSubgraphAndReport(subgraph, replacement, appended_nodes);
}

static Status ReplaceSubgraphAndReportImpl(const SubgraphBoundary &subgraph, const Graph &replacement,
                                           const bool take_ownership, std::vector<NodePtr> &appended_nodes) {
  InnerSubgraphBoundary inner_boundary;
  std::string boundary_invalid_reason;
  GE_ASSERT_SUCCESS(inner_boundary.Init(subgraph, boundary_invalid_reason), boundary_invalid_reason.c_str());
  const auto target_graph = inner_boundary.GetOwnerGraph();
  GE_ASSERT_NOTNULL(target_graph,
                    "Subgraph boundary is invalid: it has no output node or its owner graph has been cleared.");

  const auto replacement_compute_graph = GraphUtilsEx::GetComputeGraph(replacement);
  GE_ASSERT_NOTNULL(replacement_compute_graph);
  GE_ASSERT_GRAPH_SUCCESS(ge::RecoverIrDefinitions(replacement_compute_graph), "Failed to recover ir definitions");
  std::stringstream invalid_reason;
  if (!IsReplacementValid(replacement_compute_graph, subgraph, invalid_reason)) {
    GELOGE(FAILED, "[REPLACE][INVALID] replacement[%s], Reason: %s", replacement_compute_graph->GetName().c_str(),
           invalid_reason.str().c_str());
    return FAILED;
  }

  ComputeGraphPtr replacement_to_move;
  GE_ASSERT_GRAPH_SUCCESS(PrepareReplacement(replacement_compute_graph, take_ownership, replacement_to_move));
  return ReplaceSubgraph(target_graph, inner_boundary, replacement_to_move, nullptr, nullptr, &appended_nodes, false,
                         replacement_to_move == replacement_compute_graph);
}

Status ReplaceSubgraphAndReport(const SubgraphBoundary &subgraph, const Graph &replacement,
                                std::vector<NodePtr> &appended_nodes) {
  return ReplaceSubgraphAndReportImpl(subgraph, replacement, false, appended_nodes);
}

Status ReplaceSubgraphAndReport(const SubgraphBoundary &subgraph, Graph &&replacement,
                                std::vector<NodePtr> &appended_nodes) {
  return ReplaceSubgraphAndReportImpl(subgraph, replacement, true, appended_nodes);
}

Status ReplaceSubgraphWithValidatedBoundary(const InnerSubgraphBoundary &inner_boundary, Graph &&replacement,
                                            std::vector<NodePtr> &appended_nodes) {
  // 复用调用方已 Init 的 boundary（matcher 边界校验产物，含 BFS 收集节点集），
  // 不再对 SubgraphBoundary 重复 Init/重收集；IsSupportFuse 由调用方外层 CanFuse 已检
  const auto target_graph = inner_boundary.GetOwnerGraph();
  GE_ASSERT_NOTNULL(target_graph,
                    "Subgraph boundary is invalid: it has no output node or its owner graph has been cleared.");

  const auto replacement_compute_graph = GraphUtilsEx::GetComputeGraph(replacement);
  GE_ASSERT_NOTNULL(replacement_compute_graph);
  GE_ASSERT_GRAPH_SUCCESS(ge::RecoverIrDefinitions(replacement_compute_graph), "Failed to recover ir definitions");
  // 与 IsReplacementValid 等价的 IO 数量对齐 + 拓扑校验（InnerSubgraphBoundary 数量接口）
  size_t replace_input_size = 0U;
  for (const auto &node : replacement_compute_graph->GetDirectNode()) {
    if (OpTypeUtils::IsDataNode(node->GetTypePtr())) {
      replace_input_size++;
    }
  }
  GE_ASSERT_TRUE(replace_input_size == inner_boundary.GetInputNum(),
                 "Replacement input size: %zu not equal with Boundary input size: %zu.", replace_input_size,
                 inner_boundary.GetInputNum());
  const auto output_anchors = GetAllOutDataAnchors(replacement_compute_graph);
  GE_ASSERT_TRUE(!HasOutputWithoutProducer(output_anchors),
                 "Replacement graph[%s] has an output without producer, it can not be used as a replacement more than "
                 "once.",
                 replacement_compute_graph->GetName().c_str());
  GE_ASSERT_TRUE(output_anchors.size() == inner_boundary.GetOutputNum(),
                 "Replacement output size: %zu not equal with Boundary output size: %zu.", output_anchors.size(),
                 inner_boundary.GetOutputNum());
  GE_ASSERT_SUCCESS(replacement_compute_graph->TopologicalSorting(),
                    "Failed to topo sorting, There may exist cycle on replacement graph.");

  // 调用方已交出替换图所有权：能免拷贝就直接移入源节点，省去逐节点 protobuf 往返
  ComputeGraphPtr replacement_to_move;
  GE_ASSERT_GRAPH_SUCCESS(PrepareReplacement(replacement_compute_graph, true, replacement_to_move));

  return ReplaceSubgraph(target_graph, inner_boundary, replacement_to_move, nullptr, nullptr, &appended_nodes, true,
                         replacement_to_move == replacement_compute_graph);
}

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, Graph &&replacement) {
  std::vector<NodePtr> appended_nodes;
  // 公有右值重载保持深拷贝语义：存量调用方可以缓存并复用同一张替换图。
  // 融合 pass 的免拷贝收益由内部 ReplaceSubgraphWithValidatedBoundary 提供，不依赖本重载。
  return ReplaceSubgraphAndReport(subgraph, replacement, appended_nodes);
}

static Status ReplaceWithCtxImpl(const SubgraphBoundary &subgraph, const Graph &replacement, const bool take_ownership,
                                 CustomPassContext &ctx) {
  InnerSubgraphBoundary boundary;
  std::string boundary_invalid_reason;
  GE_ASSERT_SUCCESS(boundary.Init(subgraph, boundary_invalid_reason), boundary_invalid_reason.c_str());
  const auto target_graph = boundary.GetOwnerGraph();
  GE_ASSERT_NOTNULL(target_graph,
                    "Subgraph boundary is invalid: it has no output node or its owner graph has been cleared.");
  const auto replacement_compute_graph = GraphUtilsEx::GetComputeGraph(replacement);
  GE_ASSERT_NOTNULL(replacement_compute_graph);
  GE_ASSERT_GRAPH_SUCCESS(ge::RecoverIrDefinitions(replacement_compute_graph), "Recover ir definitions failed");
  std::stringstream invalid_reason;
  if (!IsReplacementValid(replacement_compute_graph, subgraph, invalid_reason)) {
    GELOGE(FAILED, "[REPLACE][INVALID] replacement[%s], Reason: %s", replacement_compute_graph->GetName().c_str(),
           invalid_reason.str().c_str());
    return FAILED;
  }

  const auto nodes_before_fuse = ToGNodes(boundary.GetNodes());
  // 自动上报结构匹配（CanFuse 之前，无论融合条件是否通过均计入match_time），
  // 避免调用方遗漏上报导致match_time/effect_time统计不对齐
  if (GraphFuseInspectorUtils::ReportMatch(nodes_before_fuse, ctx) != SUCCESS) {
    GELOGW("[REPLACE]Failed to report structure match, match_times statistic may be incomplete");
  }
  AscendString failed_reason;
  if (!GraphFuseInspectorUtils::CanFuse(nodes_before_fuse, failed_reason)) {
    const auto *reason = failed_reason.GetString();
    GELOGW("[REPLACE]CanFuse failed, reason: %s", reason == nullptr ? "" : reason);
    return FAILED;
  }

  ComputeGraphPtr replacement_to_move;
  GE_ASSERT_GRAPH_SUCCESS(PrepareReplacement(replacement_compute_graph, take_ownership, replacement_to_move));

  return ReplaceSubgraph(target_graph, boundary, replacement_to_move, &nodes_before_fuse, &ctx, nullptr, false,
                         replacement_to_move == replacement_compute_graph);
}

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, const Graph &replacement, CustomPassContext &ctx) {
  return ReplaceWithCtxImpl(subgraph, replacement, false, ctx);
}

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, Graph &&replacement, CustomPassContext &ctx) {
  // 与无 ctx 的右值重载一致：深拷贝 replacement，保持存量调用方的替换图复用语义。
  return ReplaceWithCtxImpl(subgraph, replacement, false, ctx);
}

}  // namespace fusion
}  // namespace ge
