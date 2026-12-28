/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "cast_reshape_cast_pass.h"
#include "common/checker.h"
#include "framework/common/cast_precision.h"
#include "common/ge_inner_attrs.h"
#include "graph_metadef/graph/debug/ge_util.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_utils.h"
#include "register/shape_inference.h"
#include "utils/auto_fuse_config.h"
#include "lowering/asc_lowerer/loop_common.h"
#include "base/err_msg.h"
#include "debug/ge_attr_define.h"
#include "lowering/lowerings.h"

namespace ge {

// Reshape、ExpandDims 与 FlattenV2 均为不改变数据的视图算子。
bool IsReshapeLikeView(const NodePtr &node) {
  if (node == nullptr) {
    return false;
  }
  const std::string type = node->GetType();
  return (((type == "Reshape") || (type == "ExpandDims")) && (node->GetInDataNodesSize() == 2U)) ||
         ((type == "FlattenV2") && (node->GetInDataNodesSize() == 1U));
}

// Cast -> Reshape/ExpandDims/FlattenV2 -> Cast 且首尾 dtype 一致时，
// 视图节点直接改为承载原 dtype，两端 Cast 从图中删除。
graphStatus CastReshapeCastPass::Run(const ComputeGraphPtr &graph) {
  std::vector<NodePtr> redundant_casts;
  for (const auto &node : graph->GetAllNodes()) {
    if (!IsReshapeLikeView(node)) {
      continue;
    }
    const auto in_anchor = node->GetInDataAnchor(0);
    GE_ASSERT_NOTNULL(in_anchor);
    const auto in_cast_out = in_anchor->GetPeerOutAnchor();
    GE_ASSERT_NOTNULL(in_cast_out);
    const auto in_cast = in_cast_out->GetOwnerNode();
    GE_ASSERT_NOTNULL(in_cast);
    if (in_cast->GetType() != "Cast") {
      continue;
    }
    const auto in_cast_in_anchor = in_cast->GetInDataAnchor(0);
    GE_ASSERT_NOTNULL(in_cast_in_anchor);
    const auto src = in_cast_in_anchor->GetPeerOutAnchor();
    GE_ASSERT_NOTNULL(src);
    const auto src_dtype = src->GetOwnerNode()->GetOpDesc()->GetOutputDesc(src->GetIdx()).GetDataType();
    if (IsLossyCast(src_dtype, in_cast->GetOpDesc()->GetOutputDesc(0).GetDataType())) {
      continue;
    }
    const auto out_casts = node->GetOutDataNodes();
    if (out_casts.empty()) {
      continue;
    }
    bool all_match = true;
    for (const auto &out_cast : out_casts) {
      if ((out_cast->GetType() != "Cast") || (out_cast->GetOpDesc()->GetOutputDesc(0).GetDataType() != src_dtype)) {
        all_match = false;
        break;
      }
    }
    if (!all_match) {
      continue;
    }

    // 视图节点改为直接消费 Cast 的输入，并承载原 dtype
    GE_ASSERT_GRAPH_SUCCESS(GraphUtils::ReplaceEdgeSrc(in_cast_out, in_anchor, src));
    node->GetOpDesc()->MutableInputDesc(0)->SetDataType(src_dtype);
    node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(src_dtype);
    // 出侧 Cast 的消费者改为直接消费视图节点
    const auto view_out = node->GetOutDataAnchor(0);
    GE_ASSERT_NOTNULL(view_out);
    for (const auto &out_cast : out_casts) {
      const auto out_cast_out = out_cast->GetOutDataAnchor(0);
      GE_ASSERT_NOTNULL(out_cast_out);
      for (const auto &peer : out_cast_out->GetPeerInDataAnchors()) {
        GE_ASSERT_GRAPH_SUCCESS(GraphUtils::ReplaceEdgeSrc(out_cast_out, peer, view_out));
      }
      redundant_casts.emplace_back(out_cast);
    }
    // 入侧 Cast 的其它消费者若只依赖 shape（GatherShapes/Shape），同样改为直接消费源节点；
    // 仍存在其它数据消费者时保留该 Cast
    bool in_cast_removable = true;
    for (const auto &peer : in_cast_out->GetPeerInDataAnchors()) {
      const auto peer_node = peer->GetOwnerNode();
      GE_ASSERT_NOTNULL(peer_node);
      const std::string peer_type = peer_node->GetType();
      if ((peer_type == "GatherShapes") || (peer_type == "Shape")) {
        GE_ASSERT_GRAPH_SUCCESS(GraphUtils::ReplaceEdgeSrc(in_cast_out, peer, src));
      } else {
        in_cast_removable = false;
      }
    }
    if (in_cast_removable) {
      redundant_casts.emplace_back(in_cast);
    }
    GELOGI("CastReshapeCastPass: remove redundant cast pair around %s(%s)", node->GetNamePtr(), node->GetTypePtr());
  }
  for (const auto &cast : redundant_casts) {
    GE_ASSERT_GRAPH_SUCCESS(GraphUtils::IsolateNode(cast, {0}));
    GE_ASSERT_GRAPH_SUCCESS(GraphUtils::RemoveJustNode(graph, cast));
  }
  return GRAPH_SUCCESS;
}
}  // namespace ge
