/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "concat_fusion_strategy.h"

#include "can_fuse/backend/backend_utils.h"
#include "fusion/autofuse_attrs.h"
#include "can_fuse/strategy/fusion_strategy_registry.h"
#include "utils/auto_fuse_config.h"
#include "utils/autofuse_utils.h"
#include "utils/not_fuse_reason_code.h"

namespace ge {
using namespace autofuse;
bool ConcatFusionStrategy::CanFuse(const NodePtr &node1, const NodePtr &node2) {
  const auto attr1 = BackendUtils::GetNodeAutoFuseAttr(node1);
  GE_ASSERT_NOTNULL(attr1);
  const auto attr2 = BackendUtils::GetNodeAutoFuseAttr(node2);
  GE_ASSERT_NOTNULL(attr2);

  // Concat 与 Concat 不能融合。
  if (attr1->HasFuseType(loop::FuseType::kConcat) && attr2->HasFuseType(loop::FuseType::kConcat)) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is [%s][node1 and node2 are both Concat type, Concat "
        "cannot fuse with Concat, regardless of whether it is vertical fuse or horizontal fuse]",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kConcatCanNotFuseWithConcat));
    return false;
  }

  // Concat 与 Reduce 不能融合。
  if ((attr1->HasFuseType(loop::FuseType::kConcat) && attr2->HasFuseType(loop::FuseType::kReduction)) ||
      (attr1->HasFuseType(loop::FuseType::kReduction) && attr2->HasFuseType(loop::FuseType::kConcat))) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is [%s][Concat cannot fuse with Reduce, regardless of "
        "whether it is vertical fuse or horizontal fuse]",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kConcatCanNotFuseWithReduce));
    return false;
  }

  // 3. 后融合只支持 Concat -> Pointwise/Reshape：node1 含 Concat 且 node1 在 node2 前面时，
  // 只有 CanFuseBackward 判定通过才允许融合。
  if (attr1->HasFuseType(loop::FuseType::kConcat) && BackendUtils::IsVertical(node1, node2)) {
    return CanFuseBackward(node1, node2, attr2) == SUCCESS;
  }
  return true;
}

bool ConcatFusionStrategy::CanMergeLoop(const NodePtr &node1, const NodePtr &node2) {
  auto attr_1 = BackendUtils::GetNodeAutoFuseAttr(node1);
  GE_ASSERT_NOTNULL(attr_1);
  auto attr_2 = BackendUtils::GetNodeAutoFuseAttr(node2);
  GE_ASSERT_NOTNULL(attr_2);
  // concat不能循环合并，有FusedAscBackend场景使用HasFuseType判断
  if (attr_1->HasFuseType(loop::FuseType::kConcat) || attr_2->HasFuseType(loop::FuseType::kConcat)) {
    GELOGI("node1 %s(%s) and node2 %s(%s) cannot merge.", node1->GetNamePtr(), node1->GetTypePtr(), node2->GetNamePtr(),
           node2->GetTypePtr());
    return false;
  }
  return true;
}

FusionPriority ConcatFusionStrategy::GetFusionPairPriority(const NodePtr &node1, const NodePtr &node2) {
  auto attr = BackendUtils::GetNodeAutoFuseAttr(node2);
  GE_ASSERT_NOTNULL(attr);
  FusionPriority fusion_priority = FusionPriority::DEFAULT;
  // 首轮融合才要处理，只有AscBackend场景
  if (attr->GetFuseType() == loop::FuseType::kConcat) {
    fusion_priority = FusionPriority::HIGH;
    GELOGI("node1 %s(*) and node2 %s(Concat) priority:%u.", node1->GetNamePtr(), node2->GetNamePtr(), fusion_priority);
  } else {
    auto attr = BackendUtils::GetNodeAutoFuseAttr(node1);
    GE_ASSERT_NOTNULL(attr);
    if (attr->GetFuseType() == loop::FuseType::kConcat) {
      fusion_priority = FusionPriority::HIGH;
      GELOGI("node1 %s(Concat) and node2 %s(*) priority:%u.", node1->GetNamePtr(), node2->GetNamePtr(),
             fusion_priority);
    }
  }
  return fusion_priority;
}

uint64_t ConcatFusionStrategy::GetMaxFusionNodesSize(const NodePtr &node1, const NodePtr &node2) {
  const auto &config = AutoFuseConfig::Config().GetFusionStrategySolver();
  uint64_t max_fusion_size = config.max_fusion_size;
  // concat和输入融合时不限制个数
  if (BackendUtils::IsVertical(node1, node2)) {
    auto attr = BackendUtils::GetNodeAutoFuseAttr(node2);
    GE_ASSERT_NOTNULL(attr);
    if (attr->HasFuseType(loop::FuseType::kConcat)) {
      max_fusion_size = std::numeric_limits<uint64_t>::max();
    }
  }
  GELOGI("node1 %s(*) and node2 %s(*) max_fusion_nodes_size:%lu.", node1->GetNamePtr(), node2->GetNamePtr(),
         max_fusion_size);
  return max_fusion_size;
}

uint32_t ConcatFusionStrategy::GetMaxFusionNodeInputSize(const NodePtr &node1, const NodePtr &node2) {
  const auto &config = AutoFuseConfig::Config().GetFusionStrategySolver();
  uint32_t max_input_nums_after_fuse = config.max_input_nums_after_fuse;
  // concat和输入融合时不限制个数
  if (BackendUtils::IsVertical(node1, node2)) {
    auto attr = BackendUtils::GetNodeAutoFuseAttr(node2);
    GE_ASSERT_NOTNULL(attr);
    if (attr->HasFuseType(loop::FuseType::kConcat)) {
      max_input_nums_after_fuse = std::numeric_limits<uint32_t>::max();
    }
  }
  GELOGI("node1 %s(*) and node2 %s(*) max_fusion_node_input_size:%u.", node1->GetNamePtr(), node2->GetNamePtr(),
         max_input_nums_after_fuse);
  return max_input_nums_after_fuse;
}

bool ConcatFusionStrategy::CheckSameSchedAxis(const NodePtr &node1, const NodePtr &node2, const AxisPairSet &node1_map,
                                              const AxisPairSet &node2_map, const NodeFuseInfo &node_fuse_info) {
  (void)node1_map;
  (void)node2_map;
  (void)node_fuse_info;
  // 此时node1和node2有水平融合，如果：
  // 含 Concat 的候选必须有直接数据依赖。
  if (!BackendUtils::IsVertical(node1, node2) && !BackendUtils::IsVertical(node2, node1)) {
    GELOGD("node1 %s(%s) and node2 %s(%s) only horizontal fuse, cannot fuse.", node1->GetNamePtr(),
           node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str());
    return false;
  }
  return true;
}

Status ConcatFusionStrategy::CanFuseBackward(const NodePtr &node1, const NodePtr &node2, const AutoFuseAttrs *attr2) {
  (void)attr2;
  const auto attr = BackendUtils::GetAscGraphOutputAttr(node1, node2);
  GE_ASSERT_NOTNULL(attr);
  // 后融合只支持来源于Concat输出
  if (attr->GetFuseType() != loop::FuseType::kConcat) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, the reason is [%s][node1 and node2 are vertical fuse, and node1 "
        "is Concat type, but concat node not linked to node2]",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kFusedAscBackendCanNotBackwardFuseFromNonConcat));
    return NOT_CHANGED;
  }
  // 检查整个后继片段，避免将包含 Transpose 的 Add 当作普通逐元素计算，导致分组读写偏移错误。
  if (!BackendUtils::IsOnlyPointwise(node2)) {
    GELOGI(
        "node1 %s(%s) and node2 %s(%s) cannot fuse, reason is [%s][node1 and node2 are vertical fuse, and node1 "
        "is Concat type, concat cannot backward fuse non Pointwise or Reshape type]",
        node1->GetNamePtr(), node1->GetType().c_str(), node2->GetNamePtr(), node2->GetType().c_str(),
        ge::NotFuseReasonCode(ge::NotFuseReason::kConcatCanNotBackwardFuseNonSimplestPointwise));
    return NOT_CHANGED;
  }

  GELOGD("check can fuse backward success");
  return SUCCESS;
}

REGISTER_FUSION_STRATEGY(ConcatFusionStrategy, loop::FuseType::kConcat);
}  // namespace ge
