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
  auto tmp_nodes = target_graph->FuseNodeKeepTopo(nodes_before_fusion, {tmp_opdesc});
  GE_ASSERT_TRUE(tmp_nodes.size() == 1U);

  const auto all_attrs = tmp_opdesc->GetAllAttrs();
  for (const auto &node : replacement_nodes) {
    for (const auto &attr : all_attrs) {
      GE_ASSERT_SUCCESS(node->GetOpDesc()->TrySetAttr(attr.first, attr.second));
    }
  }
  GE_ASSERT_SUCCESS(target_graph->RemoveNode(tmp_nodes[0]));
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
  Status remove_status = SUCCESS;
  std::unordered_set<NodePtr> removed_nodes;
  while (remove_status != NOT_CHANGED) {
    remove_status = NOT_CHANGED;
    for (const auto &node : subgraph_nodes) {
      if (node->GetOutDataNodesSize() == 0U && removed_nodes.insert(node).second) {
        GE_ASSERT_SUCCESS(GraphUtils::IsolateNode(node, {}));
        GE_ASSERT_SUCCESS(GraphUtils::RemoveNodeWithoutRelink(target_graph, node));
        GE_ASSERT_SUCCESS(node->ClearOwnerGraph(nullptr));
        GELOGI("[REPLACE]Remove node [%s][%s] from graph [%s] success", node->GetNamePtr(), node->GetTypePtr(),
               target_graph->GetName().c_str());
        remove_status = SUCCESS;
      }
    }
  }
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
                       CustomPassContext *ctx = nullptr) {
  std::string unsupport_fuse_reason;
  // todo check subgraph is valid
  GE_ASSERT_TRUE(target_graph->IsSupportFuse(subgraph.GetNodes(), unsupport_fuse_reason),
                 unsupport_fuse_reason.c_str());

  const std::vector<NodePtr> r_nodes_except_io = CollectNodes(replacement);
  GE_ASSERT_SUCCESS(InheritedOriginAttrAndOpName(subgraph, r_nodes_except_io));
  GE_ASSERT_SUCCESS(MakeSureReplacementNodeNameUnique(target_graph, replacement, subgraph.GetNodes()));

  std::map<int32_t, NodePtr> r_index_2_data_node;
  std::map<int32_t, OutDataAnchorPtr> r_index_2_output_data_anchor;
  GE_ASSERT_SUCCESS(CollectIO(replacement, r_index_2_data_node, r_index_2_output_data_anchor));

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
  return SUCCESS;
};
}  // namespace

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, const Graph &replacement) {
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

  // copy replacement
  ComputeGraphPtr replacement_backup = MakeShared<ComputeGraph>("replacement");
  GE_ASSERT_NOTNULL(replacement_backup);
  GE_ASSERT_SUCCESS(GraphUtils::CopyComputeGraph(replacement_compute_graph, replacement_backup));

  return ReplaceSubgraph(target_graph, inner_boundary, replacement_backup);
}

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, Graph &&replacement) {
  return Replace(subgraph, replacement);
}

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, const Graph &replacement, CustomPassContext &ctx) {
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

  ComputeGraphPtr replacement_backup = MakeShared<ComputeGraph>("replacement");
  GE_ASSERT_NOTNULL(replacement_backup);
  GE_ASSERT_SUCCESS(GraphUtils::CopyComputeGraph(replacement_compute_graph, replacement_backup));

  return ReplaceSubgraph(target_graph, boundary, replacement_backup, &nodes_before_fuse, &ctx);
}

Status SubgraphRewriter::Replace(const SubgraphBoundary &subgraph, Graph &&replacement, CustomPassContext &ctx) {
  return Replace(subgraph, replacement, ctx);
}

}  // namespace fusion
}  // namespace ge
