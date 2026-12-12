/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "cube_fusion_strategy.h"
#include <algorithm>
#include "common/autofuse_backend_spec_api.h"
#include "can_fuse/backend/backend_utils.h"
#include "post_process/scheduler_adapter/adaption_complete_node_attrs.h"
#include "fusion/autofuse_attrs.h"
#include "can_fuse/strategy/fusion_strategy_registry.h"
#include "utils/auto_fuse_config.h"
#include "utils/autofuse_utils.h"
#include "utils/not_fuse_reason_code.h"

namespace ge {
using namespace autofuse;
bool HasBatchBroadcast(int32_t axis_size, std::vector<ViewOpAttrInfo> &attr_infos, const NodePtr &node2) {
  auto batch_axis_size = axis_size - 2U;
  for (const auto &attr_info : attr_infos) {
    GELOGD("try to find batch axis(axis size %d) broadcast with broadcast info(%s) in node2 %s(%s)", axis_size,
           AutofuseUtils::VectorToStr(attr_info.broadcast_info).c_str(), node2->GetNamePtr(), node2->GetType().c_str());
    for (auto axis_id : attr_info.broadcast_info) {
      // 非m、n轴broadcast则是batch轴broadcast，n、m轴总是总是在内轴
      if (axis_id < batch_axis_size) {
        return true;
      }
    }
  }
  return false;
}

bool IsIndirectLinksWithoutBatchBroadcast(const NodePtr &node1, const NodePtr &node2,
                                          const std::vector<std::pair<int32_t, int32_t>> &direct_links) {
  std::unordered_set<int32_t> direct_links_node2_indices;
  for (const auto &link : direct_links) {
    direct_links_node2_indices.insert(link.second);
  }

  TensorAttrInfo temp_graph_attr;
  auto asc_graph = BackendUtils::GetNodeFusedAscGraph(node1);
  GE_ASSERT_NOTNULL(asc_graph);
  GE_ASSERT_SUCCESS(BackendUtils::GetGraphAttrInfo(*asc_graph, temp_graph_attr));
  GE_ASSERT_TRUE(temp_graph_attr.axis.size() < static_cast<uint32_t>(std::numeric_limits<int32_t>::max()));
  auto axis_size = static_cast<int32_t>(temp_graph_attr.axis.size());
  ComputeGraphPtr graph;
  GE_ASSERT_SUCCESS(BackendUtils::GetNodeFusedGraph(node2, graph));
  const auto subgraph_input_nodes = graph->GetInputNodes();
  for (size_t i = 0U; i < subgraph_input_nodes.size(); ++i) {
    int32_t index = static_cast<int32_t>(i);
    GELOGD("try to find batch axis broadcast in node1 %s(%s) input(%d)", node1->GetNamePtr(), node1->GetType().c_str(),
           index);
    if (direct_links_node2_indices.find(index) == direct_links_node2_indices.end()) {
      std::vector<ViewOpAttrInfo> attr_infos;
      GE_ASSERT_SUCCESS(BackendUtils::CollectInputLoadViewInfos(node2, index, attr_infos));
      if (HasBatchBroadcast(axis_size, attr_infos, node2)) {
        GELOGI(
            "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [node1 is Cube, node2 is Pointwise but "
            "node2 has batch axis broadcast].",
            node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
            ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseWithViewElementwise));
        return false;
      }
    }
  }
  return true;
}

bool HasUniformCubeBroadcastOutputs(const NodePtr &node1, const NodePtr &node2, AscGraph &pointwise_graph,
                                    const std::vector<Expression> &full_shape) {
  // A broadcast callback cannot also return the unbroadcast Cube result.
  for (const auto &consumer : node1->GetOutDataNodes()) {
    if (consumer != node2 &&
        (BackendUtils::GetNodeAutoFuseAttr(consumer) != nullptr || BackendUtils::IsNetOutputNode(consumer))) {
      GELOGD("Cube broadcast has an external consumer %s.", consumer->GetNamePtr());
      return false;
    }
  }
  for (const auto &output_node : pointwise_graph.GetAllNodes()) {
    if (output_node->GetType() != kStoreType || output_node->outputs().size() != 1UL) {
      continue;
    }
    const auto &repeats = output_node->outputs[0].attr.repeats;
    if (repeats.size() != full_shape.size() ||
        !std::equal(repeats.begin(), repeats.end(), full_shape.begin(), BackendUtils::IsEq)) {
      GELOGD("Cube broadcast has a smaller output %s.", output_node->GetNamePtr());
      return false;
    }
  }
  return true;
}

bool IsDirectLinksWithInnerBroadcast(const NodePtr &node1, const NodePtr &node2,
                                     const std::vector<std::pair<int32_t, int32_t>> &direct_links) {
  TensorAttrInfo temp_graph_attr;
  auto asc_graph = BackendUtils::GetNodeFusedAscGraph(node1);
  GE_ASSERT_NOTNULL(asc_graph);
  GE_ASSERT_SUCCESS(BackendUtils::GetGraphAttrInfo(*asc_graph, temp_graph_attr));
  GE_ASSERT_TRUE(temp_graph_attr.axis.size() < static_cast<uint32_t>(std::numeric_limits<int32_t>::max()));
  auto axis_size = static_cast<int32_t>(temp_graph_attr.axis.size());
  // Only Cube-output direct inputs use the consumer's axis space.
  // Other input checks retain the original Cube-axis boundary.
  const auto pointwise_graph = BackendUtils::GetNodeFusedAscGraph(node2);
  if (pointwise_graph != nullptr) {
    TensorAttrInfo pointwise_attr;
    GE_ASSERT_SUCCESS(BackendUtils::GetGraphAttrInfo(*pointwise_graph, pointwise_attr));
    GE_ASSERT_TRUE(pointwise_attr.axis.size() < static_cast<uint32_t>(std::numeric_limits<int32_t>::max()));
    axis_size = static_cast<int32_t>(pointwise_attr.axis.size());
  }
  std::vector<ViewOpAttrInfo> cube_output_views;
  for (const auto &link : direct_links) {
    std::vector<ViewOpAttrInfo> attr_infos;
    GE_ASSERT_SUCCESS(BackendUtils::CollectInputLoadViewInfos(node2, link.second, attr_infos));
    cube_output_views.insert(cube_output_views.end(), attr_infos.begin(), attr_infos.end());
    bool has_view = false;
    bool only_inner_broadcast = true;
    for (const auto &attr_info : attr_infos) {
      // 后端不支持融合包含 transpose 或 slice 的 view。
      if ((!attr_info.transpose_info.empty()) || attr_info.slice_info.two_slice_node_flag) {
        has_view = true;
        only_inner_broadcast = false;
        break;
      }
      has_view = has_view || !attr_info.broadcast_info.empty();
    }
    if (has_view && only_inner_broadcast) {
      const auto node2_attr = BackendUtils::GetNodeAutoFuseAttr(node2);
      GE_ASSERT_NOTNULL(node2_attr);
      if (!node2_attr->GetReshapeAxisChanges().empty()) {
        GELOGI("Reject Cube output broadcast with reshape axis changes in %s, count=%zu.", node2->GetNamePtr(),
               node2_attr->GetReshapeAxisChanges().size());
        return false;
      }
    }
    // 允许无 view 的 Load 直连或仅沿 M/N 轴广播。transpose、slice 和 batch 轴广播不支持融合。
    if (has_view && (!only_inner_broadcast || HasBatchBroadcast(axis_size, attr_infos, node2))) {
      GELOGI(
          "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [node1 is Cube, node2 is Pointwise but "
          "node2 input, which links to node1, has a view op].",
          node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
          ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseWithViewElementwise));
      return false;
    }
    if (has_view) {
      // Output broadcasting is supported only for MatMul/BatchMatMul, not Conv callbacks.
      const std::vector<std::string> conv_types = {
          kConv2D,       kConv2DBias,       kConv2DOffset,      kConv2DOffsetBias,
          kExtendConv2D, kExtendConv2DBias, kExtendConv2DScale, kExtendConv2DBiasScale};
      if (BackendUtils::HasTypesInAscgraph(node1, conv_types)) {
        GELOGD("Conv output broadcast cannot fuse with pointwise node %s.", node2->GetNamePtr());
        return false;
      }
      auto pointwise_graph = BackendUtils::GetNodeFusedAscGraph(node2);
      GE_ASSERT_NOTNULL(pointwise_graph);
      TensorAttrInfo pointwise_graph_attr;
      GE_ASSERT_SUCCESS(BackendUtils::GetGraphAttrInfo(*pointwise_graph, pointwise_graph_attr));
      if (!HasUniformCubeBroadcastOutputs(node1, node2, *pointwise_graph, pointwise_graph_attr.repeats)) {
        return false;
      }
      GE_ASSERT_TRUE(pointwise_graph_attr.axis.size() >= 2U);
      const auto m_index = pointwise_graph_attr.axis.size() - 2U;
      const auto m_axis = pointwise_graph_attr.axis[m_index];
      for (const auto &attr_info : attr_infos) {
        if (std::find(attr_info.broadcast_info.begin(), attr_info.broadcast_info.end(), m_axis) ==
            attr_info.broadcast_info.end()) {
          continue;
        }
        int64_t full_m = 0;
        if (!pointwise_graph_attr.repeats[m_index].GetConstValue(full_m) || full_m <= 0) {
          GELOGI(
              "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [Cube output broadcasts on a "
              "dynamic M axis].",
              node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
              ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseWithViewElementwise));
          return false;
        }
      }
      GELOGI("node1 %s(%s) and node2 %s(%s) can fuse, node2 input, which link to node1 has inner axis broadcast.",
             node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str());
    }
  }
  auto expected_views = cube_output_views;
  return BackendUtils::IsSameBroadCastInfo(expected_views, cube_output_views);
}

bool CanFuseWithElementwise(const NodePtr &node1, const NodePtr &node2) {
  const auto attr1 = BackendUtils::GetNodeAutoFuseAttr(node1);
  GE_ASSERT_NOTNULL(attr1);
  const auto attr2 = BackendUtils::GetNodeAutoFuseAttr(node2);
  GE_ASSERT_NOTNULL(attr2);
  // cube不支持水平融合
  if (!BackendUtils::IsVertical(node1, node2)) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [node1 is Cube, node2 is Pointwise but "
        "node1 and node2 are not vertically related].",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseHoriZontal));
    return false;
  }
  // 直连路径允许 M/N 轴广播，后端通过广播重铺或零步长读取估算向量内存用量。
  NodeFuseInfo node_fuse_info;
  GE_ASSERT_SUCCESS(node_fuse_info.UpdateNodeFuseInfo(node1, node2));
  if (!IsDirectLinksWithInnerBroadcast(node1, node2, node_fuse_info.GetNode1ToNode2LinkMap())) {
    return false;
  }
  // node1和node2非直连路径中包含batch轴和broadcast，后端暂不支持融合
  if (!IsIndirectLinksWithoutBatchBroadcast(node1, node2, node_fuse_info.GetNode1ToNode2LinkMap())) {
    return false;
  }
  std::vector<std::string> target_types1 = {};  // 如果不支持有某个node类型，可以加在这里例如 kScalarType
  if (BackendUtils::HasTypesInAscgraph(node2, target_types1)) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [node1 is Cube, node2 is Pointwise but "
        "node2 has type(scalar or cast), which is unsupported].",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseWithUnsupportedType));
    return false;
  }
  // node2暂不支持仅有"ExpandDims", "Reshape", "Squeeze", "Unsqueeze"的elementwise,会改轴且走不到ub全载模板
  std::vector<std::string> target_types2 = {kExpandDimsType, kReshapeType, kSqueezeType, kUnsqueezeType};
  if (BackendUtils::OnlyHasTypesInAscgraph(node2, target_types2)) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [node1 is Cube, node2 is Pointwise but "
        "node2 has only ExpandDims or Reshape or Squeeze or Unsqueeze].",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseWithNotComputeNode));
    return false;
  }
  return true;
}

bool CubeFusionStrategy::CanFuse(const NodePtr &node1, const NodePtr &node2) {
  // 1、cube在部分芯片不支持融合
  const auto backend_spec = ge::GetAutofuseBackendSpec();
  GE_ASSERT_NOTNULL(backend_spec);
  if (!backend_spec->enable_matmul_lowering_to_matmul) {
    GELOGI("node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [Cube cannot fuse in this chip type].",
           node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
           ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseInThisChip));
    return false;
  }
  const auto attr1 = BackendUtils::GetNodeAutoFuseAttr(node1);
  GE_ASSERT_NOTNULL(attr1);
  const auto attr2 = BackendUtils::GetNodeAutoFuseAttr(node2);
  GE_ASSERT_NOTNULL(attr2);

  // 2.cube不能前融合
  if (attr2->HasFuseType(loop::FuseType::kCube)) {
    GELOGI("node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is[%s] [Cube cannot fuse forward].",
           node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
           ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseForward));
    return false;
  }

  // 3.cube不能和非elementwise融合
  if (!(attr1->HasFuseType(loop::FuseType::kCube) && BackendUtils::IsOnlyPointwise(node2))) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, reason is[%s] [node1 is Cube, node2 is not Pointwise or Reshape].",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kCubeCanNotFuseWithNotElementwise));
    return false;
  }

  // 4. cube只能和elementwise垂直融合
  if (!CanFuseWithElementwise(node1, node2)) {
    return false;
  }

  return true;
}

// cube 向下垂直融合，设置优先级
FusionPriority CubeFusionStrategy::GetFusionPairPriority(const NodePtr &node1, const NodePtr &node2) {
  auto attr = BackendUtils::GetNodeAutoFuseAttr(node1);
  GE_ASSERT_NOTNULL(attr);
  FusionPriority fusion_priority = FusionPriority::DEFAULT;
  // 首轮融合才要处理，只有AscBackend场景
  if ((attr->GetFuseType() == loop::FuseType::kCube) && BackendUtils::IsVertical(node1, node2)) {
    fusion_priority = FusionPriority::LOW;  // 防止影响当前网络已融合结构，在已融合结构基础上再做cube融合
    GELOGI("node1 %s(Cube) --> node2 %s(*) priority:%u.", node1->GetNamePtr(), node2->GetNamePtr(), fusion_priority);
  }
  return fusion_priority;
}

uint64_t CubeFusionStrategy::GetMaxFusionNodesSize(const NodePtr &node1, const NodePtr &node2) {
  const auto &config = AutoFuseConfig::Config().GetFusionStrategySolver();
  // cube支持和64个vector融合，1+64
  uint64_t max_fusion_size = config.max_fusion_size + 1U;
  GELOGI("node1 %s(*) and node2 %s(*) max_fusion_nodes_size:%lu.", node1->GetNamePtr(), node2->GetNamePtr(),
         max_fusion_size);
  return max_fusion_size;
}

REGISTER_FUSION_STRATEGY(CubeFusionStrategy, loop::FuseType::kCube);
}  // namespace ge
