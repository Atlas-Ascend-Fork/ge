/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "graph/optimize/mem_layout_conflict_optimize/mem_layout_conflict_util.h"
#include "graph/optimize/mem_layout_conflict_optimize/checker/check_register.h"
#include "graph/utils/op_type_utils.h"
#include "framework/omg/parser/parser_types.h"
#include "graph/optimize/mem_layout_conflict_optimize/checker/checker_log.h"

namespace ge {
Status NotSupportRefreshInputChecker(CheckFuncContext &context) {
  if ((!context.graph_info.is_feature_map_refreshable) &&
      (!MemLayoutConflictUtil::HasNotSupportPhysicalMemoryRefreshNode(context))) {
    GELOGI(
        "[MemConflict] feature map is not refreshable and does not have not-support-physical-memory-refresh node."
        " [%s][%s] and [%s][%s] do not need to insert identity.",
        context.node_a.node_->GetNamePtr(), CheckerLog::ToStr(context.type_a).c_str(),
        context.node_b.node_->GetNamePtr(), CheckerLog::ToStr(context.type_b).c_str());
    return SUCCESS;
  }

  auto unrefresh_in_node_index_io = context.node_a;
  if (MemLayoutConflictUtil::IsContainTargetType(context.type_b,
                                                 ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT)) {
    unrefresh_in_node_index_io = context.node_b;
  }
  context.result.insert(unrefresh_in_node_index_io.node_->GetInAnchor(unrefresh_in_node_index_io.index_));
  GE_MEM_LAYOUT_CONFLICT_LOGI(context, unrefresh_in_node_index_io);
  return SUCCESS;
}

/*
 * Send与Receive配对使用，两者的地址刷新类型需要保持一致。动态shape根图下的静态子图中，HcomReceive的输出
 * 落在固定feature内存，而HcomSend、HcomReceive直连子图输入Data的输入是零拷贝的，仍落在普通feature内存，
 * 导致刷新类型不一致。这里把这类输入加入冲突集合，在其前面插入Identity，使输入也进入固定feature内存。
 */
Status UserInputAndNormalInputOfHcomSendReceiveChecker(CheckFuncContext &context) {
  // node_a、node_b一个是子图Data的输出，另一个是读取该内存的算子输入
  const NodeIndexIO &input_index_io =
      MemLayoutConflictUtil::IsContainTargetType(context.type_a, ANCHOR_ATTR_USER_MEMORY_INPUT) ? context.node_b
                                                                                                : context.node_a;
  const auto &owner_graph = input_index_io.node_ptr_->GetOwnerComputeGraph();
  bool is_fixed_addr_prior = false;
  (void)ge::AttrUtils::GetBool(input_index_io.node_ptr_->GetOpDesc(), ATTR_NAME_IS_FIXED_ADDR_PRIOR,
                               is_fixed_addr_prior);
  // 冲突配对按共用内存的锚点建立，Send、Receive经其他算子转接读取Data时也会配对，这里只处理直连Data的输入
  const auto input_anchor = input_index_io.node_ptr_->GetInDataAnchor(input_index_io.index_);
  const auto peer_out_anchor = (input_anchor != nullptr) ? input_anchor->GetPeerOutAnchor() : nullptr;
  const bool is_direct_from_data =
      (peer_out_anchor != nullptr) && OpTypeUtils::IsDataNode(peer_out_anchor->GetOwnerNode()->GetType());
  const auto &op_type = input_index_io.node_ptr_->GetType();
  const bool is_send_receive = (op_type == HCOMSEND) || (op_type == HCOMRECEIVE);
  // 只处理动态shape根图下的静态子图；纯静态图由算子级的不可刷新判断负责
  if (context.graph_info.is_root_graph_static || (!MemLayoutConflictUtil::IsStaticGraph(owner_graph)) ||
      (!is_fixed_addr_prior) || (!is_send_receive) || (!is_direct_from_data)) {
    return SUCCESS;
  }
  context.result.insert(input_index_io.node_ptr_->GetInAnchor(input_index_io.index_));
  GE_MEM_LAYOUT_CONFLICT_LOGI(context, input_index_io);
  return SUCCESS;
}

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_IMMUTABLE_ADDRESS_OUTPUT,
              NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT,
              ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT,
              ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_OUTPUT, NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_CONTINUOUS_INPUT,
              NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_CONTINUOUS_OUTPUT,
              NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_NOPADDING_CONTINUOUS_INPUT,
              NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_NOPADDING_CONTINUOUS_OUTPUT,
              NotSupportRefreshInputChecker);
REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_RTS_SPECIAL_TYPE_INPUT,
              NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_RTS_SPECIAL_TYPE_OUTPUT,
              NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_NORMAL_INPUT,
              NotSupportRefreshInputChecker);

REGISTER_FUNC(ANCHOR_ATTR_UNSUPPORTED_ADDRESS_REFRESH_OPERATOR_INPUT, ANCHOR_ATTR_NORMAL_OUTPUT,
              NotSupportRefreshInputChecker);
REGISTER_FUNC(ANCHOR_ATTR_USER_MEMORY_INPUT, ANCHOR_ATTR_NORMAL_INPUT, UserInputAndNormalInputOfHcomSendReceiveChecker);
}  // namespace ge
