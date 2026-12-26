/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include <string>
#include "common/mem_conflict_share_graph.h"
#include "result_checker.h"
#include "graph/compute_graph.h"
#include "compiler/graph/optimize/mem_layout_conflict_optimize/mem_layout_conflict_optimizer.h"
#include "rt_external_mem.h"

namespace ge {
class UtestMemLayoutConflictHcomSendReceiveInput : public testing::Test {
 protected:
  void SetUp() {}
  void TearDown() {}
};

namespace {
NodePtr FindTarget(const ComputeGraphPtr &graph) {
  for (const auto &node : graph->GetAllNodes()) {
    if (node->GetName() == "target") {
      return node;
    }
  }
  return nullptr;
}

NodePtr GetInputNode(const NodePtr &node, const int index) {
  const auto in_anchor = node->GetInDataAnchor(index);
  if ((in_anchor == nullptr) || (in_anchor->GetPeerOutAnchor() == nullptr)) {
    return nullptr;
  }
  return in_anchor->GetPeerOutAnchor()->GetOwnerNode();
}

void SetFixedAddrPrior(const ComputeGraphPtr &graph, const bool is_fixed_addr_prior) {
  const auto target = FindTarget(graph);
  ASSERT_NE(target, nullptr);
  ASSERT_TRUE(AttrUtils::SetBool(target->GetOpDesc(), ATTR_NAME_IS_FIXED_ADDR_PRIOR, is_fixed_addr_prior));
}

/*
 *     data
 *      |
 *    target
 *      |
 *  netoutput
 */
ComputeGraphPtr BuildStaticGraphWithTarget(const std::string &target_type, const bool is_fixed_addr_prior) {
  DEF_GRAPH(g1) {
    CHAIN(NODE("data", DATA)->NODE("target", target_type)->NODE("netoutput", NETOUTPUT));
  };
  auto graph = ToComputeGraph(g1);
  SetFixedAddrPrior(graph, is_fixed_addr_prior);
  return graph;
}

/*
 * unknown graph                    known sub graph
 *      op1                         +--------------+
 *       |                         |    data      |
 * partitioned_call                |     |        |
 *       |                         | [normal_op]  |
 *      op2                        |     |        |
 *                                 |   target     |
 *                                 |     |        |
 *                                 | netoutput    |
 *                                 +--------------+
 */
ComputeGraphPtr BuildUnknownGraphWithTargetInKnownSubgraph(const std::string &target_type,
                                                           const bool is_fixed_addr_prior, const bool with_normal_op) {
  const auto sub_data = OP_CFG(DATA).ParentNodeIndex(0);
  DEF_GRAPH(sub_1) {
    if (with_normal_op) {
      CHAIN(NODE("data", sub_data)->NODE("normal_op", ADD)->NODE("target", target_type)->NODE("netoutput", NETOUTPUT));
    } else {
      CHAIN(NODE("data", sub_data)->NODE("target", target_type)->NODE("netoutput", NETOUTPUT));
    }
  };
  DEF_GRAPH(g1) {
    CHAIN(NODE("op1", ADD)->NODE("partitioned_call", PARTITIONEDCALL, sub_1)->NODE("op2", ADD));
  };
  auto graph = ToComputeGraph(g1);
  graph->SetGraphUnknownFlag(true);
  SetFixedAddrPrior(graph, is_fixed_addr_prior);
  return graph;
}

void CheckIdentityAfterData(const ComputeGraphPtr &graph) {
  EXPECT_EQ(mem_check::ResultChecker::CheckIdentityBefore(graph, {{"target"}}), GRAPH_SUCCESS);
  EXPECT_EQ(mem_check::ResultChecker::CheckIdentityNum(graph, 1U), GRAPH_SUCCESS);
  const auto target = FindTarget(graph);
  ASSERT_NE(target, nullptr);
  const auto identity = GetInputNode(target, 0);
  ASSERT_NE(identity, nullptr);
  const auto data = GetInputNode(identity, 0);
  ASSERT_NE(data, nullptr);
  EXPECT_EQ(data->GetType(), DATA);
}
}  // namespace

/*
 * target为HcomSend，输入直连子图Data
 */
TEST_F(UtestMemLayoutConflictHcomSendReceiveInput, UnknownRoot_HcomSendInputFromData_InsertIdentity_Success) {
  auto graph = BuildUnknownGraphWithTargetInKnownSubgraph(HCOMSEND, true, false);
  MemLayoutConflictOptimizer mem_check_pass;
  ASSERT_EQ(mem_check_pass.Run(graph), GRAPH_SUCCESS);
  CheckIdentityAfterData(graph);
}

/*
 * target为HcomReceive，输入直连子图Data
 */
TEST_F(UtestMemLayoutConflictHcomSendReceiveInput, UnknownRoot_HcomReceiveInputFromData_InsertIdentity_Success) {
  auto graph = BuildUnknownGraphWithTargetInKnownSubgraph(HCOMRECEIVE, true, false);
  MemLayoutConflictOptimizer mem_check_pass;
  ASSERT_EQ(mem_check_pass.Run(graph), GRAPH_SUCCESS);
  CheckIdentityAfterData(graph);
}

/*
 * target的固定地址优先属性取值为false
 */
TEST_F(UtestMemLayoutConflictHcomSendReceiveInput,
       UnknownRoot_HcomSendFixedAddrPriorIsFalse_NotInsertIdentity_Success) {
  auto graph = BuildUnknownGraphWithTargetInKnownSubgraph(HCOMSEND, false, false);
  MemLayoutConflictOptimizer mem_check_pass;
  ASSERT_EQ(mem_check_pass.Run(graph), GRAPH_SUCCESS);
  EXPECT_EQ(mem_check::ResultChecker::CheckIdentityNum(graph, 0U), GRAPH_SUCCESS);
}

/*
 * target为其他HCCL算子
 */
TEST_F(UtestMemLayoutConflictHcomSendReceiveInput, UnknownRoot_OtherHcomOpInputFromData_NotInsertIdentity_Success) {
  auto graph = BuildUnknownGraphWithTargetInKnownSubgraph(HCOMALLREDUCE, true, false);
  MemLayoutConflictOptimizer mem_check_pass;
  ASSERT_EQ(mem_check_pass.Run(graph), GRAPH_SUCCESS);
  EXPECT_EQ(mem_check::ResultChecker::CheckIdentityNum(graph, 0U), GRAPH_SUCCESS);
}

/*
 * target为HcomReceive，但输入来自普通算子而非直连子图Data
 */
TEST_F(UtestMemLayoutConflictHcomSendReceiveInput, UnknownRoot_HcomReceiveInputFromNormalOp_NotInsertIdentity_Success) {
  auto graph = BuildUnknownGraphWithTargetInKnownSubgraph(HCOMRECEIVE, true, true);
  MemLayoutConflictOptimizer mem_check_pass;
  ASSERT_EQ(mem_check_pass.Run(graph), GRAPH_SUCCESS);
  EXPECT_EQ(mem_check::ResultChecker::CheckIdentityNum(graph, 0U), GRAPH_SUCCESS);
}

/*
 * 纯静态图不处理
 */
TEST_F(UtestMemLayoutConflictHcomSendReceiveInput, StaticRoot_HcomSendInputFromData_NotInsertIdentity_Success) {
  FeatureMapRefreshOptionGuarder fm_refresh_guarder;
  auto graph = BuildStaticGraphWithTarget(HCOMSEND, true);
  MemLayoutConflictOptimizer mem_check_pass;
  ASSERT_EQ(mem_check_pass.Run(graph), GRAPH_SUCCESS);
  EXPECT_EQ(mem_check::ResultChecker::CheckIdentityNum(graph, 0U), GRAPH_SUCCESS);
}
}  // namespace ge
