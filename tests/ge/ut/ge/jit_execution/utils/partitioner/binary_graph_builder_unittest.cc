/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include "jit_execution/utils/partitioner/binary_graph_builder.h"
#include "common/ge_common/ge_types.h"
#include "compiler/graph/passes/feature/auto_fuse_pass.h"
#include "compiler/graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_inference.h"
#include "compiler/graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_symbolizer.h"
#include "faker/space_registry_faker.h"
#include "graph/passes/graph_builder_utils.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/ge_local_context.h"
#include "graph/operator_factory_impl.h"
#include "graph/utils/graph_dump_utils.h"
#include "graph/utils/op_desc_utils.h"

using namespace testing;
using namespace ge;

class BinaryGraphBuilderUT : public testing::Test {
 protected:
  void SetUp() override {
    setenv("DUMP_GE_GRAPH", "2", 1);
    setenv("DUMP_GRAPH_LEVEL", "1", 1);
  }
  void TearDown() override {
    unsetenv("DUMP_GE_GRAPH");
    unsetenv("DUMP_GRAPH_LEVEL");
  }
  BinaryGraphBuilder graph_builder_;
};

bool CheckNodesIsExistInGraph(const ComputeGraphPtr &graph, const std::vector<NodePtr> &nodes) {
  for (const auto &node : nodes) {
    auto it = graph->FindNode(node->GetName());
    if (it == nullptr) {
      return false;
    }
  }
  return true;
}

bool CheckNodesIsSameLinkInGraph(const ComputeGraphPtr &graph, const std::vector<NodePtr> &nodes) {
  for (const auto &node : nodes) {
    auto it = graph->FindNode(node->GetName());
    if (it == nullptr) {
      return false;
    }
    if (!(*it == *node)) {
      std::cout << it->GetName() << ", " << node->GetName() << std::endl;
      return false;
    }
  }
  return true;
}

/*
 *      data1  data2
 *         \    /
 *          add1     var   data3
 *            \     /   \   /
 *              add2     mul
 *                \      /
 *                netoutput
 */
void BuildGraphForTestInOrOutNodeGenerate(ComputeGraphPtr &graph, std::vector<NodePtr> &sliced_nodes,
                                          std::vector<NodePtr> &remaining_nodes) {
  auto builder = ut::GraphBuilder("Origin_Graph");
  const auto &data1 = builder.AddNode("data1", DATA, 1, 1);
  const auto &data2 = builder.AddNode("data2", DATA, 1, 1);
  const auto &add1 = builder.AddNode("add1", "Add", 2, 1);
  const auto &var = builder.AddNode("var", VARIABLE, 0, 1);
  const auto &data3 = builder.AddNode("data3", DATA, 1, 1);
  const auto &add2 = builder.AddNode("add2", "Add", 2, 1);
  const auto &mul = builder.AddNode("mul", "Mul", 2, 1);
  const auto &netoutput = builder.AddNode("netoutput", NETOUTPUT, 2, 0);

  builder.AddDataEdge(data1, 0, add1, 0);
  builder.AddDataEdge(data2, 0, add1, 1);
  builder.AddDataEdge(add1, 0, add2, 0);
  builder.AddDataEdge(var, 0, add2, 1);
  builder.AddDataEdge(var, 0, mul, 0);
  builder.AddDataEdge(data3, 0, mul, 1);
  builder.AddDataEdge(add2, 0, netoutput, 0);
  builder.AddDataEdge(mul, 0, netoutput, 1);

  graph = builder.GetGraph();

  sliced_nodes.push_back(data1);
  sliced_nodes.push_back(data2);
  sliced_nodes.push_back(var);
  sliced_nodes.push_back(data3);

  remaining_nodes.push_back(add1);
  remaining_nodes.push_back(add2);
  remaining_nodes.push_back(mul);
  remaining_nodes.push_back(netoutput);
}

TEST_F(BinaryGraphBuilderUT, return_nullptr_when_input_null_nodes) {
  std::vector<NodePtr> infered_nodes;
  auto graph = graph_builder_.BuildGraph(infered_nodes, "Sliced_Graph");
  EXPECT_EQ(graph, nullptr);
}

TEST_F(BinaryGraphBuilderUT, return_graph_with_same_node_link_when_give_all_nodes_in_origin_graph) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);
  std::vector<NodePtr> all_nodes;
  all_nodes.insert(all_nodes.end(), sliced_nodes.begin(), sliced_nodes.end());
  all_nodes.insert(all_nodes.end(), remaining_nodes.begin(), remaining_nodes.end());
  auto origin_graph = graph_builder_.BuildGraph(all_nodes, "Origin_Graph");
  EXPECT_TRUE(CheckNodesIsExistInGraph(origin_graph, all_nodes));

  EXPECT_EQ(origin_graph->GetAllNodesSize(), all_nodes.size());
  EXPECT_TRUE(CheckNodesIsSameLinkInGraph(origin_graph, all_nodes));
}

TEST_F(BinaryGraphBuilderUT, return_graph_with_add_input_data_node_and_link_when_give_nodes_without_input_node) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);
  auto remaining_graph = graph_builder_.BuildGraph(remaining_nodes, "Remaining_Graph");
  EXPECT_TRUE(CheckNodesIsExistInGraph(remaining_graph, remaining_nodes));

  EXPECT_EQ(remaining_graph->GetAllNodesSize(), remaining_nodes.size() + 5);
  EXPECT_EQ(remaining_graph->GetInputNodes().size(), 5);
}

TEST_F(BinaryGraphBuilderUT, return_graph_with_add_netout_node_and_link_when_give_nodes_without_output_node) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);
  auto sliced_graph = graph_builder_.BuildGraph(sliced_nodes, "Sliced_Graph");
  EXPECT_TRUE(CheckNodesIsExistInGraph(sliced_graph, sliced_nodes));

  EXPECT_EQ(sliced_graph->GetAllNodesSize(), sliced_nodes.size() + 1);
  EXPECT_NE(sliced_graph->GetOrUpdateNetOutputNode(), nullptr);
  EXPECT_EQ(sliced_graph->GetOrUpdateNetOutputNode()->GetAllInDataAnchors().size(), 4);
}

TEST_F(BinaryGraphBuilderUT, return_two_graph_with_io_link_when_give_two_nodes_from_one_graph) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);

  auto sliced_graph = graph_builder_.BuildGraph(sliced_nodes, "Sliced_Graph");
  auto remaining_graph = graph_builder_.BuildGraph(remaining_nodes, "Remaining_Graph");

  BinaryGraphIOLinkage io_link;
  io_link.sliced_graph = sliced_graph;
  io_link.remaining_graph = remaining_graph;
  io_link.infered_nodes = sliced_nodes;
  io_link.uninfer_nodes = remaining_nodes;

  auto ret = graph_builder_.GetIOMapping(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);

  GraphMapping target_mapping = {{"data1", {{0, {{"add1", 0}}}}},
                                 {"data2", {{0, {{"add1", 1}}}}},
                                 {"var", {{0, {{"add2", 1}, {"mul", 0}}}}},
                                 {"data3", {{0, {{"mul", 1}}}}}};
  EXPECT_EQ(io_link.binary_graph_mapping, target_mapping);

  auto netout_node = sliced_graph->GetOrUpdateNetOutputNode();
  auto in_data_nodes = remaining_graph->GetInputNodes();
  for (const auto &io_idx_pair : io_link.out_idx_2_in_idxs) {
    auto out_name = netout_node->GetInDataAnchor(io_idx_pair.first)->GetPeerOutAnchor()->GetOwnerNode()->GetName();
    auto out_idx = netout_node->GetInDataAnchor(io_idx_pair.first)->GetPeerOutAnchor()->GetIdx();
    auto in_name = in_data_nodes.at(io_idx_pair.second)
                       ->GetOutDataAnchor(0)
                       ->GetPeerInDataAnchors()
                       .at(0)
                       ->GetOwnerNode()
                       ->GetName();
    auto in_idx = in_data_nodes.at(io_idx_pair.second)->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetIdx();
    int64_t data_index;
    ASSERT_TRUE(AttrUtils::GetInt(in_data_nodes.at(io_idx_pair.second)->GetOpDesc(), ATTR_NAME_INDEX, data_index));
    ASSERT_EQ(data_index, io_idx_pair.first);
    auto out_to_in_idx = target_mapping.find(out_name);
    ASSERT_TRUE(out_to_in_idx != target_mapping.end());
    auto peer_datas = out_to_in_idx->second.find(out_idx);
    std::pair<std::string, uint32_t> peer_data{in_name, in_idx};
    auto it = std::find(peer_datas->second.begin(), peer_datas->second.end(), peer_data);
    ASSERT_TRUE(it != peer_datas->second.end());
  }
  GE_DUMP(sliced_graph, "sliced_graph");
  GE_DUMP(remaining_graph, "remaining_graph");
}

TEST_F(BinaryGraphBuilderUT, return_remaining_graph_input_with_var_node_when_sliced_graph_out_is_var) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);

  auto sliced_graph = graph_builder_.BuildGraph(sliced_nodes, "Sliced_Graph");
  auto remaining_graph = graph_builder_.BuildGraph(remaining_nodes, "Remaining_Graph");

  BinaryGraphIOLinkage io_link;
  io_link.sliced_graph = sliced_graph;
  io_link.remaining_graph = remaining_graph;
  io_link.infered_nodes = sliced_nodes;
  io_link.uninfer_nodes = remaining_nodes;

  auto ret = graph_builder_.GetIOMapping(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);

  auto mul_node = remaining_graph->FindNode("mul");
  auto node_type = mul_node->GetInDataAnchor(0)->GetPeerOutAnchor()->GetOwnerNode()->GetType();
  EXPECT_EQ(node_type, DATA);

  auto add2_node = remaining_graph->FindNode("add2");
  node_type = add2_node->GetInDataAnchor(1)->GetPeerOutAnchor()->GetOwnerNode()->GetType();
  EXPECT_EQ(node_type, DATA);

  EXPECT_EQ(remaining_graph->GetAllNodesSize(), 9);
  EXPECT_EQ(remaining_graph->GetInputNodes().size(), 5);

  ret = graph_builder_.ReplaceInputNode(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);

  node_type = mul_node->GetInDataAnchor(0)->GetPeerOutAnchor()->GetOwnerNode()->GetType();
  EXPECT_EQ(node_type, VARIABLE);

  node_type = add2_node->GetInDataAnchor(1)->GetPeerOutAnchor()->GetOwnerNode()->GetType();
  EXPECT_EQ(node_type, VARIABLE);

  EXPECT_EQ(remaining_graph->GetAllNodesSize(), 8);
  EXPECT_EQ(remaining_graph->GetInputNodes().size(), 3);
  EXPECT_EQ(io_link.out_idx_2_in_idxs.size(), 3);

  auto var_node = remaining_graph->FindNode("var");
  EXPECT_EQ(mul_node->GetInDataAnchor(0)->GetPeerOutAnchor()->GetOwnerNode(), var_node);
  EXPECT_EQ(mul_node->GetInDataAnchor(0)->GetPeerOutAnchor()->GetOwnerNode(),
            add2_node->GetInDataAnchor(1)->GetPeerOutAnchor()->GetOwnerNode());
}

TEST_F(BinaryGraphBuilderUT, return_sliced_graph_output_unlink_var_node_when_sliced_graph_out_is_var) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);

  auto sliced_graph = graph_builder_.BuildGraph(sliced_nodes, "Sliced_Graph");
  auto remaining_graph = graph_builder_.BuildGraph(remaining_nodes, "Remaining_Graph");

  BinaryGraphIOLinkage io_link;
  io_link.sliced_graph = sliced_graph;
  io_link.remaining_graph = remaining_graph;
  io_link.infered_nodes = sliced_nodes;
  io_link.uninfer_nodes = remaining_nodes;

  auto ret = graph_builder_.GetIOMapping(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);

  auto netout = sliced_graph->FindFirstNodeMatchType(NETOUTPUT);
  EXPECT_NE(netout, nullptr);
  EXPECT_EQ(netout->GetAllInDataAnchorsSize(), 4);
  EXPECT_EQ(netout->GetOpDesc()->GetAllInputsDesc().size(), 4);
  EXPECT_EQ(io_link.out_idx_2_in_idxs.size(), 5);
  EXPECT_EQ(io_link.sliced_graph->GetOutputSize(), 4);
  auto data1 = sliced_graph->FindNode("data1");
  auto data2 = sliced_graph->FindNode("data2");
  auto data3 = sliced_graph->FindNode("data3");
  auto var = sliced_graph->FindNode("var");

  EXPECT_EQ(data1->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode(),
            data2->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode());
  EXPECT_EQ(data2->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode(),
            data3->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode());
  EXPECT_EQ(data3->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode(),
            var->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode());

  ret = graph_builder_.ReplaceInputNode(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);

  auto old_netout = netout;
  netout = sliced_graph->FindFirstNodeMatchType(NETOUTPUT);
  EXPECT_NE(old_netout, netout);
  EXPECT_EQ(netout->GetAllInDataAnchorsSize(), 3);
  EXPECT_EQ(netout->GetOpDesc()->GetAllInputsDesc().size(), 3);
  EXPECT_EQ(io_link.out_idx_2_in_idxs.size(), 3);
  EXPECT_EQ(io_link.sliced_graph->GetOutputSize(), 3);

  for (uint32_t index = 0; index < netout->GetAllInDataAnchorsSize(); ++index) {
    auto in_data_anchor = netout->GetInDataAnchor(index);
    EXPECT_EQ(index, in_data_anchor->GetIdx());
    auto peer_node = in_data_anchor->GetPeerOutAnchor()->GetOwnerNode();
    auto peer_idex = in_data_anchor->GetPeerOutAnchor()->GetIdx();
    EXPECT_NE(peer_node, nullptr);
    EXPECT_EQ(peer_node->GetOpDesc()->GetOutputDesc(peer_idex), netout->GetOpDesc()->GetInputDesc(index));
  }

  EXPECT_EQ(data1->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode(),
            data2->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode());
  EXPECT_EQ(data2->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode(),
            data3->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode());
  EXPECT_EQ(var->GetOutDataAnchor(0)->GetPeerInDataAnchors().size(), 0);
  EXPECT_EQ(data3->GetOutDataAnchor(0)->GetPeerInDataAnchors().at(0)->GetOwnerNode(),
            var->GetOutControlAnchor()->GetPeerInControlAnchors().at(0)->GetOwnerNode());
}

TEST_F(BinaryGraphBuilderUT, return_remaining_graph_input_merge_node_when_sliced_graph_out_is_same_one_node) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);

  auto sliced_graph = graph_builder_.BuildGraph(sliced_nodes, "Sliced_Graph");
  auto remaining_graph = graph_builder_.BuildGraph(remaining_nodes, "Remaining_Graph");

  BinaryGraphIOLinkage io_link;
  io_link.sliced_graph = sliced_graph;
  io_link.remaining_graph = remaining_graph;
  io_link.infered_nodes = sliced_nodes;
  io_link.uninfer_nodes = remaining_nodes;

  auto ret = graph_builder_.GetIOMapping(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);
  EXPECT_EQ(remaining_graph->GetInputNodes().size(), 5);
  ret = graph_builder_.MergeSameInputNode(io_link);
  EXPECT_EQ(remaining_graph->GetInputNodes().size(), 4);
  auto mul_node = remaining_graph->FindNode("mul");
  auto add2_node = remaining_graph->FindNode("add2");
  EXPECT_EQ(mul_node->GetInDataAnchor(0)->GetPeerOutAnchor()->GetOwnerNode(),
            add2_node->GetInDataAnchor(1)->GetPeerOutAnchor()->GetOwnerNode());
}

namespace {
BinaryGraphIOLinkage BuildMultiGroupMergeIO(const BinaryGraphBuilder &graph_builder) {
  ut::GraphBuilder origin_builder("Origin_Multi_Group_Merge");
  std::vector<NodePtr> sources;
  std::vector<NodePtr> consumers;
  for (size_t i = 0U; i < 2U; ++i) {
    sources.push_back(origin_builder.AddNode("source_" + std::to_string(i), DATA, 0, 1));
  }
  for (size_t i = 0U; i < 4U; ++i) {
    consumers.push_back(origin_builder.AddNode("relu_" + std::to_string(i), "Relu", 1, 1));
  }
  const auto netoutput = origin_builder.AddNode("netoutput", NETOUTPUT, 4, 0);
  for (size_t i = 0U; i < consumers.size(); ++i) {
    origin_builder.AddDataEdge(sources[i / 2U], 0, consumers[i], 0);
    origin_builder.AddDataEdge(consumers[i], 0, netoutput, static_cast<int32_t>(i));
  }
  (void)origin_builder.GetGraph();

  BinaryGraphIOLinkage io_link;
  io_link.infered_nodes = sources;
  io_link.uninfer_nodes = consumers;
  io_link.uninfer_nodes.push_back(netoutput);
  io_link.sliced_graph = graph_builder.BuildGraph(sources, "Sliced_Multi_Group");
  io_link.remaining_graph = graph_builder.BuildGraph(io_link.uninfer_nodes, "Remaining_Multi_Group");
  EXPECT_EQ(graph_builder.GetIOMapping(io_link), GRAPH_SUCCESS);
  return io_link;
}

std::map<int64_t, std::vector<int64_t>> GroupInputIndexes(const BinaryGraphIOLinkage &io_link) {
  std::map<int64_t, std::vector<int64_t>> groups;
  for (const auto &item : io_link.out_idx_2_in_idxs) {
    groups[item.first].push_back(item.second);
  }
  return groups;
}
}  // namespace

TEST_F(BinaryGraphBuilderUT, return_remaining_graph_input_merge_node_with_multiple_output_groups) {
  auto io_link = BuildMultiGroupMergeIO(graph_builder_);
  ASSERT_NE(io_link.remaining_graph, nullptr);
  ASSERT_EQ(io_link.remaining_graph->GetInputNodes().size(), 4U);
  const auto before_groups = GroupInputIndexes(io_link);
  ASSERT_EQ(before_groups.size(), 2U);
  for (const auto &group : before_groups) {
    ASSERT_EQ(group.second.size(), 2U);
  }

  ASSERT_EQ(graph_builder_.MergeSameInputNode(io_link), GRAPH_SUCCESS);
  EXPECT_EQ(io_link.remaining_graph->GetInputNodes().size(), 2U);
  const auto after_groups = GroupInputIndexes(io_link);
  ASSERT_EQ(after_groups.size(), before_groups.size());
  for (const auto &group : after_groups) {
    ASSERT_EQ(group.second.size(), 2U);
    EXPECT_EQ(group.second[0], group.second[1]);
  }

  std::vector<NodePtr> input_parents;
  for (size_t i = 0U; i < 4U; ++i) {
    const auto node = io_link.remaining_graph->FindNode("relu_" + std::to_string(i));
    ASSERT_NE(node, nullptr);
    input_parents.push_back(node->GetInDataAnchor(0)->GetPeerOutAnchor()->GetOwnerNode());
  }
  EXPECT_EQ(input_parents[0], input_parents[1]);
  EXPECT_EQ(input_parents[2], input_parents[3]);
  EXPECT_NE(input_parents[0], input_parents[2]);
}

TEST_F(BinaryGraphBuilderUT, return_remaining_graph_input_node_with_desc_when_origin_graph_has_desc) {
  ComputeGraphPtr graph;
  std::vector<NodePtr> sliced_nodes;
  std::vector<NodePtr> remaining_nodes;
  BuildGraphForTestInOrOutNodeGenerate(graph, sliced_nodes, remaining_nodes);

  auto sliced_graph = graph_builder_.BuildGraph(sliced_nodes, "Sliced_Graph");
  auto remaining_graph = graph_builder_.BuildGraph(remaining_nodes, "Remaining_Graph");

  BinaryGraphIOLinkage io_link;
  io_link.sliced_graph = sliced_graph;
  io_link.remaining_graph = remaining_graph;
  io_link.infered_nodes = sliced_nodes;
  io_link.uninfer_nodes = remaining_nodes;

  auto ret = graph_builder_.GetIOMapping(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);
  ret = graph_builder_.SetInputNodeDesc(io_link);
  EXPECT_EQ(ret, GRAPH_SUCCESS);
  auto in_data_nodes = remaining_graph->GetInputNodes();
  for (const auto &in_node : in_data_nodes) {
    EXPECT_EQ(in_node->GetOpDesc()->GetOutputDescPtr(0)->GetShape(), GeShape({1, 1, 224, 224}));
    EXPECT_EQ(in_node->GetOpDesc()->GetOutputDescPtr(0)->GetFormat(), FORMAT_NCHW);
    EXPECT_EQ(in_node->GetOpDesc()->GetOutputDescPtr(0)->GetDataType(), DT_FLOAT);
  }
}

/*
 *   data1  data2
 *      \    /
 *       sub
 *        |
 *     netoutput
 */
ut::GraphBuilder TestSubgraphBuilder() {
  ut::GraphBuilder graph_builder = ut::GraphBuilder("branch_graph");
  std::vector<int64_t> shape1 = {1, 1};
  auto data1 = graph_builder.AddNode("data1_1", "Data", 1, 1, FORMAT_NCHW, DT_INT32, shape1);
  auto data1_desc = data1->GetOpDesc();
  EXPECT_NE(data1_desc, nullptr);
  AttrUtils::SetInt(data1_desc, "_parent_node_index", 0);
  std::vector<int64_t> shape2 = {2, 2};
  auto data2 = graph_builder.AddNode("data2_1", "Data", 1, 1, FORMAT_NCHW, DT_INT32, shape2);
  auto data2_desc = data2->GetOpDesc();
  EXPECT_NE(data2_desc, nullptr);
  AttrUtils::SetInt(data2_desc, "_parent_node_index", 1);

  auto sub = graph_builder.AddNode("Sub", "Sub", 2, 1);
  std::vector<int64_t> shape3 = {8, 8};
  auto netoutput = graph_builder.AddNode("output", NETOUTPUT, 1, 0, FORMAT_NCHW, DT_INT32, shape3);
  auto input0_desc = netoutput->GetOpDesc()->MutableInputDesc(0);
  EXPECT_NE(input0_desc, nullptr);
  AttrUtils::SetInt(input0_desc, "_parent_node_index", 0);

  graph_builder.AddDataEdge(data1, 0, sub, 0);
  graph_builder.AddDataEdge(data2, 0, sub, 1);
  graph_builder.AddDataEdge(sub, 0, netoutput, 0);
  return graph_builder;
}

/*
 *   data1  data2
 *     \     /
 *      case
 *        |
 *    netoutput
 */
ut::GraphBuilder GraphBuilder() {
  ut::GraphBuilder graph_builder = ut::GraphBuilder("root_graph");
  auto data1 = graph_builder.AddNode("data1", "Data", 0, 1);
  auto data2 = graph_builder.AddNode("data2", "Data", 0, 1);
  auto case_node = graph_builder.AddNode("case", CASE, 2, 1);
  auto netoutput = graph_builder.AddNode("netoutput", NETOUTPUT, 1, 0);
  graph_builder.AddDataEdge(data1, 0, case_node, 0);
  graph_builder.AddDataEdge(data2, 0, case_node, 1);
  graph_builder.AddDataEdge(case_node, 0, netoutput, 0);

  auto parent_graph = graph_builder.GetGraph();
  auto subgraph_builder = TestSubgraphBuilder();
  auto subgraph = subgraph_builder.GetGraph();
  case_node->GetOpDesc()->AddSubgraphName(subgraph->GetName());
  case_node->GetOpDesc()->SetSubgraphInstanceName(0, subgraph->GetName());
  subgraph->SetParentNode(case_node);
  subgraph->SetParentGraph(parent_graph);
  EXPECT_EQ(parent_graph->AddSubgraph(subgraph->GetName(), subgraph), GRAPH_SUCCESS);
  return graph_builder;
}

TEST_F(BinaryGraphBuilderUT, return_sliced_graph_with_subgrapg_when_infered_node_contain_subgraph) {
  auto graph_builder = GraphBuilder();
  auto parent_graph = graph_builder.GetGraph();
  auto subgraphs = parent_graph->GetAllSubgraphs();
  EXPECT_EQ(subgraphs.size(), 1);

  auto data1_node = parent_graph->FindNode("data1");
  auto data2_node = parent_graph->FindNode("data2");
  auto case_node = parent_graph->FindNode("case");
  std::vector<NodePtr> sliced_nodes{data1_node, data2_node, case_node};

  auto sliced_graph = graph_builder_.BuildGraph(sliced_nodes, "Sliced_Graph");
  EXPECT_NE(sliced_graph, nullptr);
  auto new_subgraphs = sliced_graph->GetAllSubgraphs();
  EXPECT_EQ(new_subgraphs.size(), 1);
  auto new_case_node = sliced_graph->FindNode("case");
  const auto &subgraph_names = new_case_node->GetOpDesc()->GetSubgraphInstanceNames();
  EXPECT_EQ(subgraph_names.size(), 1);
  auto subgraph = sliced_graph->GetSubgraph(subgraph_names[0]);
  EXPECT_EQ(subgraph->GetAllNodesSize(), 4);
}

namespace {
constexpr size_t kLogicalDataNum = 10U;
constexpr size_t kLogicalBoolDataNum = 8U;

struct NodeSpec {
  std::string name;
  std::string type;
  int32_t input_num;
  int32_t output_num;
  DataType data_type;
};

void RegisterOpCreator(const std::string &type, size_t input_num) {
  const OpCreatorV2 creator = [type, input_num](const AscendString &name) {
    auto desc = std::make_shared<OpDesc>(name.GetString(), type);
    for (size_t i = 0U; i < input_num; ++i) {
      desc->AppendIrInput("x" + std::to_string(i + 1U), kIrInputRequired);
      desc->AddInputDesc(GeTensorDesc());
    }
    desc->AppendIrOutput("y", kIrOutputRequired);
    desc->AddOutputDesc(GeTensorDesc());
    return OpDescUtils::CreateOperatorFromOpDesc(desc);
  };
  (void)OperatorFactoryImpl::RegisterOperatorCreator(type, creator);
}

void RegisterAutofuseTestOps() {
  RegisterOpCreator(DATA, 0U);
  RegisterOpCreator(CONSTANT, 0U);
  for (const auto &type : {ADD, MUL, SUB, "Div", "LogicalAnd", "LogicalOr", "Less"}) {
    RegisterOpCreator(type, 2U);
  }
}

// 两条 2LogicalAnd + LogicalOr 分支及独立 Less 分支汇入 NetOutput。
// 两次构图仅反转节点分配顺序，模拟不同运行中 NodePtr 顺序变化，图语义和节点名保持不变。
ComputeGraphPtr BuildLogicalGraph(bool reverse_allocation) {
  std::vector<NodeSpec> specs;
  for (size_t i = 0U; i < kLogicalDataNum; ++i) {
    specs.push_back({"data_" + std::to_string(i), DATA, 0, 1, i < kLogicalBoolDataNum ? DT_BOOL : DT_FLOAT});
  }
  for (size_t i = 0U; i < 4U; ++i) {
    specs.push_back({"logical_and_" + std::to_string(i), "LogicalAnd", 2, 1, DT_BOOL});
  }
  specs.push_back({"logical_or_0", "LogicalOr", 2, 1, DT_BOOL});
  specs.push_back({"logical_or_1", "LogicalOr", 2, 1, DT_BOOL});
  specs.push_back({"less", "Less", 2, 1, DT_FLOAT});
  specs.push_back({"netoutput", NETOUTPUT, 3, 0, DT_BOOL});
  if (reverse_allocation) {
    std::reverse(specs.begin(), specs.end());
  }

  ut::GraphBuilder builder("Origin_Logical_Graph");
  std::map<std::string, NodePtr> nodes;
  for (const auto &spec : specs) {
    nodes[spec.name] =
        builder.AddNode(spec.name, spec.type, spec.input_num, spec.output_num, FORMAT_ND, spec.data_type, {4});
  }
  auto connect = [&builder, &nodes](const std::string &src, const std::string &dst, int32_t dst_idx) {
    builder.AddDataEdge(nodes.at(src), 0, nodes.at(dst), dst_idx);
  };
  for (size_t i = 0U; i < 4U; ++i) {
    connect("data_" + std::to_string(i * 2U), "logical_and_" + std::to_string(i), 0);
    connect("data_" + std::to_string(i * 2U + 1U), "logical_and_" + std::to_string(i), 1);
  }
  connect("logical_and_0", "logical_or_0", 0);
  connect("logical_and_1", "logical_or_0", 1);
  connect("logical_and_2", "logical_or_1", 0);
  connect("logical_and_3", "logical_or_1", 1);
  connect("data_8", "less", 0);
  connect("data_9", "less", 1);
  connect("logical_or_0", "netoutput", 0);
  connect("logical_or_1", "netoutput", 1);
  connect("less", "netoutput", 2);
  nodes.at("less")->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_BOOL);
  for (size_t i = 0U; i < kLogicalDataNum; ++i) {
    AttrUtils::SetInt(nodes.at("data_" + std::to_string(i))->GetOpDesc(), "index", static_cast<int64_t>(i));
  }
  for (const auto &item : nodes) {
    const auto &node = item.second;
    const auto &desc = node->GetOpDesc();
    if (node->GetType() != NETOUTPUT) {
      if (node->GetType() != DATA) {
        desc->AppendIrInput("x1", kIrInputRequired);
        desc->AppendIrInput("x2", kIrInputRequired);
      }
      desc->AppendIrOutput("y", kIrOutputRequired);
    }
    for (size_t i = 0U; i < desc->GetAllInputsSize(); ++i) {
      const auto &tensor = desc->MutableInputDesc(i);
      tensor->SetOriginShape(tensor->GetShape());
      tensor->SetOriginDataType(tensor->GetDataType());
    }
    for (size_t i = 0U; i < desc->GetOutputsSize(); ++i) {
      const auto &tensor = desc->MutableOutputDesc(i);
      tensor->SetOriginShape(tensor->GetShape());
      tensor->SetOriginDataType(tensor->GetDataType());
    }
  }
  return builder.GetGraph();
}

std::vector<NodePtr> GetDirectNodes(const ComputeGraphPtr &graph) {
  const auto &nodes = graph->GetDirectNode();
  return {nodes.begin(), nodes.end()};
}

std::vector<std::string> GetOrderedNodeNamesAndIds(const ComputeGraphPtr &graph) {
  std::vector<std::string> result;
  for (const auto &node : graph->GetDirectNode()) {
    result.push_back(node->GetName() + ":" + std::to_string(node->GetOpDesc()->GetId()));
  }
  return result;
}

std::vector<std::string> GetAutofuseNodeNames(const ComputeGraphPtr &graph) {
  std::vector<std::string> names;
  for (const auto &node : graph->GetAllNodes()) {
    if (node->GetName().find("autofuse_") == 0U) {
      names.push_back(node->GetName());
    }
  }
  return names;
}

Status RunAutoFuse(const ComputeGraphPtr &graph) {
  std::vector<GeTensor> inputs;
  for (size_t i = 0U; i < kLogicalDataNum; ++i) {
    GeTensorDesc desc;
    desc.SetShape(GeShape({4}));
    desc.SetOriginShape(GeShape({4}));
    desc.SetDataType(i < kLogicalBoolDataNum ? DT_BOOL : DT_FLOAT);
    inputs.emplace_back(desc);
  }
  GE_ASSERT_SUCCESS(SymbolicShapeSymbolizer::Symbolize(graph, inputs));
  SymbolicShapeInference symbolic_shape_inference;
  GE_ASSERT_SUCCESS(symbolic_shape_inference.Infer(graph));
  AutoFusePass pass;
  return pass.Run(graph);
}
}  // namespace

// 同一语义图在节点分配和插入顺序不同的情况下，也应产生相同的 EP 顺序和 AF 名称。
TEST_F(BinaryGraphBuilderUT, af_names_deterministic_for_equivalent_ep_pointer_orders) {
  // slow_test_limit = 3000, 连续执行两轮符号推导与 AutoFuse，覆盖率构建会增加运行时开销。
  const auto old_options = GetThreadLocalContext().GetAllGlobalOptions();
  auto options = old_options;
  options[OPTION_TOPOSORTING_MODE] = std::to_string(static_cast<int32_t>(TopoSortingMode::kDFS));
  GetThreadLocalContext().SetGlobalOption(options);

  const auto origin0 = BuildLogicalGraph(false);
  const auto origin1 = BuildLogicalGraph(true);
  const auto sliced0 = graph_builder_.BuildGraph(GetDirectNodes(origin0), "Sliced_Graph");
  const auto sliced1 = graph_builder_.BuildGraph(GetDirectNodes(origin1), "Sliced_Graph");
  GetThreadLocalContext().SetGlobalOption(old_options);

  ASSERT_NE(sliced0, nullptr);
  ASSERT_NE(sliced1, nullptr);
  EXPECT_EQ(GetOrderedNodeNamesAndIds(sliced0), GetOrderedNodeNamesAndIds(sliced1));

  GetThreadLocalContext().SetGlobalOption(options);
  RegisterAutofuseTestOps();
  gert::LoadDefaultSpaceRegistry();
  const Status fuse_status0 = RunAutoFuse(sliced0);
  const Status fuse_status1 = RunAutoFuse(sliced1);
  gert::UnLoadDefaultSpaceRegistry();
  GetThreadLocalContext().SetGlobalOption(old_options);
  EXPECT_EQ(fuse_status0, SUCCESS);
  EXPECT_EQ(fuse_status1, SUCCESS);
  const auto autofuse_names0 = GetAutofuseNodeNames(sliced0);
  const auto autofuse_names1 = GetAutofuseNodeNames(sliced1);
  EXPECT_FALSE(autofuse_names0.empty());
  EXPECT_FALSE(autofuse_names1.empty());
  EXPECT_EQ(autofuse_names0, autofuse_names1);
}
