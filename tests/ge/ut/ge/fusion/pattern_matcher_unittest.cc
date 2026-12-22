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
#include <gmock/gmock.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <thread>
#include <vector>
#include "common/share_graph.h"
#include "es_ge_test_ops.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"

#include "stub/gert_runtime_stub.h"

#include "ge/fusion/pattern_matcher.h"
#include "ge/fusion/pattern.h"
#include "graph/fusion/pattern_matcher_impl.h"
namespace ge {
namespace fusion {
namespace {
void ExpectMatchedNodeEqualWith(const std::unique_ptr<MatchResult> &match, const NodePtr &p_node,
                                const std::string &expect_matched_node_name) {
  GNode matched_node;
  EXPECT_EQ(match->GetMatchedNode(NodeAdapter::Node2GNode(p_node), matched_node), SUCCESS);
  EXPECT_STREQ(NodeAdapter::GNode2Node(matched_node)->GetNamePtr(), expect_matched_node_name.c_str());
}

void ExpectMatchedBoundaryEqualWith(const SubgraphBoundary &actual_boundary, const SubgraphBoundary &expect_boundary) {
  std::vector<SubgraphInput> actual_inputs;
  std::vector<SubgraphInput> expect_inputs;
  EXPECT_EQ(actual_boundary.GetAllInputs(actual_inputs), SUCCESS);
  EXPECT_EQ(expect_boundary.GetAllInputs(expect_inputs), SUCCESS);
  EXPECT_EQ(actual_inputs.size(), expect_inputs.size());
  for (size_t i = 0U; i < actual_inputs.size(); ++i) {
    auto actual_node_inputs = actual_inputs[i].GetAllInputs();
    auto expect_node_inputs = expect_inputs[i].GetAllInputs();
    EXPECT_EQ(actual_node_inputs.size(), expect_node_inputs.size());
    for (size_t j = 0U; j < actual_node_inputs.size(); ++j) {
      EXPECT_EQ(NodeAdapter::GNode2Node(actual_node_inputs[j].node),
                NodeAdapter::GNode2Node(expect_node_inputs[j].node));
      EXPECT_EQ(actual_node_inputs[j].index, expect_node_inputs[j].index);
    }
  }

  std::vector<SubgraphOutput> actual_outputs;
  std::vector<SubgraphOutput> expect_outputs;
  EXPECT_EQ(actual_boundary.GetAllOutputs(actual_outputs), SUCCESS);
  EXPECT_EQ(expect_boundary.GetAllOutputs(expect_outputs), SUCCESS);
  EXPECT_EQ(actual_outputs.size(), expect_outputs.size());
  for (size_t i = 0U; i < actual_outputs.size(); ++i) {
    NodeIo actual_node_output;
    EXPECT_EQ(actual_outputs[i].GetOutput(actual_node_output), SUCCESS);
    NodeIo expect_node_output;
    EXPECT_EQ(expect_outputs[i].GetOutput(expect_node_output), SUCCESS);
    EXPECT_EQ(NodeAdapter::GNode2Node(actual_node_output.node), NodeAdapter::GNode2Node(expect_node_output.node));
    EXPECT_EQ(actual_node_output.index, expect_node_output.index);
  }
}

/**
 *                          data3   data4
 *                              \     /
 *                     data2    add0
 *                        \      /
 *                          add
 *                           |
 *        data0  data1     cast1
 *            \     \      /
 *             addlayernorm
 *              /   |  |  |
 *           cast2  |  |  |
 *              \   |  | /
 *               netoutput
 * @param cast_dst_type
 * @return
 */
std::unique_ptr<Graph> BuildPartialOutputAnchorsAsPatternOutputGraph(DataType cast_dst_type) {
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data0 = EsCreateGraphInput(esb_graph, 0);
  auto data1 = EsCreateGraphInput(esb_graph, 1);
  auto data2 = EsCreateGraphInput(esb_graph, 2);
  auto data3 = EsCreateGraphInput(esb_graph, 3);
  auto data4 = EsCreateGraphInput(esb_graph, 4);
  auto add = EsAdd(data2, EsAdd(data3, data4));
  auto cast1 = EsCast(add, cast_dst_type);
  auto add_layer_norm =
      EsAddLayerNorm(data0, data1, cast1, EsCreateScalarInt32(esb_graph, 1), EsCreateScalarInt32(esb_graph, 1), 0, 0);
  auto cast2 = EsCast(add_layer_norm.x, cast_dst_type);
  esb_graph->SetGraphOutput(cast2, 0);
  esb_graph->SetGraphOutput(add_layer_norm.mean, 1);
  esb_graph->SetGraphOutput(add_layer_norm.rstd, 2);
  esb_graph->SetGraphOutput(add_layer_norm.x, 3);
  return pattern_graph.BuildAndReset();
}
}  // namespace
using namespace es;
GraphPtr BuildIrAttrSharedGraph(const std::string &name) {
  auto builder = es::EsGraphBuilder(name.c_str());
  auto esb_graph = builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(relu, 0);
  return builder.BuildAndReset();
}

class UtestPatternMatcher : public testing::Test {
 public:
  static void SetUpTestSuite() {
    target_graph0 = GraphUtilsEx::CreateGraphFromComputeGraph(gert::ShareGraph::LstmpGraph());
    target_graph1 = GraphUtilsEx::CreateGraphFromComputeGraph(gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph());
  }
  static void TearDownTestSuite() {}

 private:
  static std::unordered_map<std::string, EsCTensorHolder *> case_2_tensor_;

 protected:
  static Graph target_graph0;
  static Graph target_graph1;
};
/**

                                                                                            g1

                                                                   ┌──────────────┐     ┌─────────┐ ┌─────────────────┐
                                                                   │   c2894_4    │     │ c2894_5 │ │ y_reshape_const │
                                                                   └──────────────┘     └─────────┘ └─────────────────┘
                                                                     │                    │ │ │ (0,2)              │
  (0,5)                                        │ (0,1) ∨                    ∨ ∨ ┌──────────────────────┐  (0,1)
  ┌──────────────────────────────┐  (0,0)   ┌──────────────┐  (0,0)   ┌─────────────────┐  (0,0)   ┌───────────┐ │
  c2894_3        │ ───────> │                              │ ───────> │ transdata_17 │ ───────> │    y_reshape    │
  ───────> │ NetOutput │ <┐ └──────────────────────┘          │                              │          └──────────────┘
  └─────────────────┘          └───────────┘  │ (0,3)    │                              │ ∧            │
  ┌──────────────────────────────────────────────────────────────> │                              │ │            │ │ │
  │                                                                   │            │ │ ┌──────────────────────┐ │ │
  (2,0)   ┌──────────────┐  (0,2)                                  │            │ │                              │
  x_reshape_const    │          │            drnnv3            │ ───────> │ transdata_13 │
  ────────────────────────────────────────┘            │ (0,1) │                              └──────────────────────┘
  │                              │          └──────────────┘                                                      │ │ │
  │                              │                                                                                │ │ │
  (0,1)                         │                              │ │ │                                ∨ │ │ │ │
  ┌────────────────┐  (0,0)   ┌──────────────────────┐          │                              │  (1,0) ┌──────────────┐
  │ │  │ inputs_float32 │ ───────> │      x_reshape       │          │                              │ ───────> │
  transdata_15 │ ─────────────────────────────────────────────────────┘ │  └────────────────┘ └──────────────────────┘
  └──────────────────────────────┘          └──────────────┘ │                                │ ∧                    ∧
  │                                │ (0,0)                           │ (0,0)              │ (0,4)
  │                                ∨                                 │                    │
  │                              ┌──────────────────────┐            │                    │
  │                              │     transdata_4      │ ───────────┘                    │
  │                              └──────────────────────┘                                 │
  │                              ┌──────────────────────┐  (0,0)   ┌──────────────┐       │
  │                              │  cell_state_float32  │ ───────> │ transdata_10 │ ──────┘
  │                              └──────────────────────┘          └──────────────┘
  │
  └──────────────────────────────────────────────────────────────────┐
                                                                     │
                                 ┌──────────────────────┐  (0,0)   ┌──────────────┐
                                 │ hidden_state_float32 │ ───────> │ transdata_8  │
                                 └──────────────────────┘          └──────────────┘
 */
Graph UtestPatternMatcher::target_graph0;

/**

┌───────┐  (0,0)   ┌────────┐  (0,0)   ┌─────┐  (0,0)   ┌─────┐  (0,0)   ┌───────────┐
│ data1 │ ───────> │  abs1  │ ───────> │ exp │ ───────> │ add │ ───────> │ NetOutput │
└───────┘          └────────┘          └─────┘          └─────┘          └───────────┘
                     │                                    ∧
                     │ (0,0)                              │
                     ∨                                    │
                   ┌────────┐  (0,1)                      │
                   │  relu  │ ────────────────────────────┘
                   └────────┘
 */
Graph UtestPatternMatcher::target_graph1;
/**
 * single node match
 *      data
 *        |
 *     transdata
 *        |
 *       out
 */
TEST_F(UtestPatternMatcher, SingleNode_1Input_1Output_Match) {
  auto target_compute_graph = GraphUtilsEx::GetComputeGraph(target_graph0);
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
  esb_graph->SetGraphOutput(transdata, 0);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;

  while ((match = matcher.MatchNext()), match != nullptr) {
    AscendString node_name;
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 6);
  std::vector<std::string> expect_match_node_name = {"transdata_10", "transdata_13", "transdata_15",
                                                     "transdata_17", "transdata_4",  "transdata_8"};
  std::vector<std::string> expect_match_node_input_name = {
      "cell_state_float32", "drnnv3", "drnnv3", "drnnv3", "x_reshape", "hidden_state_float32"};
  GNode transdata10;
  for (size_t i = 0u; i < match_ret.size(); ++i) {
    if (i == 0) {
      match_ret[i]->GetMatchedNode(NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(transdata->GetProducer())),
                                   transdata10);
    }
    ExpectMatchedNodeEqualWith(match_ret[i], NodeAdapter::GNode2Node(transdata->GetProducer()),
                               expect_match_node_name[i]);
    std::cout << match_ret[i]->ToAscendString().GetString() << std::endl;
  }
  auto actual_boundary = match_ret[0]->ToSubgraphBoundary();
  EXPECT_NE(actual_boundary, nullptr);
  SubgraphBoundary expect_boundary;
  SubgraphInput expect_subgraph_input;
  expect_subgraph_input.AddInput({transdata10, 0});
  expect_boundary.AddInput(0, std::move(expect_subgraph_input));
  SubgraphOutput expect_subgraph_output;
  expect_subgraph_output.SetOutput({transdata10, 0});
  expect_boundary.AddOutput(0, std::move(expect_subgraph_output));
  ExpectMatchedBoundaryEqualWith(*actual_boundary, expect_boundary);
}

/**
 * single node match
 *      data    const
 *        |    /
 *     reshape
 *        |
 *       out
 */
TEST_F(UtestPatternMatcher, SingleNode_2Input_1Output_WithConst_Match) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);

  std::vector<int64_t> x_reshape_const_data({-1, 1, 256});
  std::vector<int64_t> x_reshape_shape({3});

  auto shape_const =
      EsCreateConstInt64(esb_graph, x_reshape_const_data.data(), x_reshape_shape.data(), x_reshape_shape.size());
  auto reshape = EsReshape(data, shape_const, 0, 0);
  esb_graph->SetGraphOutput(reshape, 0);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 2);
  std::vector<std::string> expect_match_node_name = {"x_reshape", "y_reshape"};
  for (size_t i = 0u; i < match_ret.size(); ++i) {
    ExpectMatchedNodeEqualWith(match_ret[i], NodeAdapter::GNode2Node(reshape->GetProducer()),
                               expect_match_node_name[i]);
  }
}

/**
 * single node match
 *      data    const
 *        |    /
 *     reshape
 *        |
 *       out
 */
TEST_F(UtestPatternMatcher, SingleNode_2Input_1Output_WithConst_EnableValueMatch_ValueMiss) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);

  std::vector<int64_t> x_reshape_const_data({-1, 2, 256});
  std::vector<int64_t> x_reshape_shape({3});

  auto shape_const =
      EsCreateConstInt64(esb_graph, x_reshape_const_data.data(), x_reshape_shape.data(), x_reshape_shape.size());
  auto reshape = EsReshape(data, shape_const, 0, 0);
  esb_graph->SetGraphOutput(reshape, 0);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  auto matcher_config = PatternMatcherConfigBuilder().EnableConstValueMatch().Build();
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0), std::move(matcher_config));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 0);
}

/**
 *      data    const
 *        |    /
 *     reshape
 *        |
 *     transdata
 *       |
 *      out
 */
TEST_F(UtestPatternMatcher, TwoNode_2Input_1Output_WithConst_Match) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);

  std::vector<int64_t> x_reshape_const_data({-1, 1, 256});
  std::vector<int64_t> x_reshape_shape({3});
  auto shape_const =
      EsCreateConstInt64(esb_graph, x_reshape_const_data.data(), x_reshape_shape.data(), x_reshape_shape.size());
  auto reshape = EsReshape(data, shape_const, 0, 0);
  auto transdata = EsTransData(reshape, "0", "29", 0, 0, 0);
  esb_graph->SetGraphOutput(transdata, 0);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  GraphUtils::DumpGEGraphToOnnx(*GraphUtilsEx::GetComputeGraph(target_graph0).get(), "LSTM");
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 1);
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(reshape->GetProducer()), "x_reshape");
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(transdata->GetProducer()), "transdata_4");
}

/**
 * pattern graph:    target graph:
 *
 *    data                data
 *     |                   |
 *    abs1                abs1
 *   /   \               /  \
 *  exp  relu          exp   relu
 *                       \   /
 *                       add
 *                        |
 *                     netoutput

 */
TEST_F(UtestPatternMatcher, 3Node_1Input_2Output_Match) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto abs1 = EsAbs(data);
  auto exp = EsExp(abs1, 0, 0, 0);
  auto relu = EsRelu(abs1);
  esb_graph->SetGraphOutput(exp, 0);
  esb_graph->SetGraphOutput(relu, 1);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph1));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 1);
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(abs1->GetProducer()), "abs1");
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(exp->GetProducer()), "exp");
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(relu->GetProducer()), "relu");
}

/**
 * pattern graph:    target graph:
 *
 *                       data
 *                        |
 *    data                abs1
 *   /   \               /  \
 *  exp  relu          exp   relu
 *                       \   /
 *                       add
 *                        |
 *                     netoutput

*/
TEST_F(UtestPatternMatcher, PatternInput_MultiConsumer_Match) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto exp = EsExp(data, 0, 0, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(exp, 0);
  esb_graph->SetGraphOutput(relu, 1);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph1));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 1);
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(exp->GetProducer()), "exp");
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(relu->GetProducer()), "relu");

  std::vector<std::string> expected_matched_nodes({"exp", "relu"});
  auto matched_nodes = match_ret[0]->GetMatchedNodes();
  EXPECT_EQ(matched_nodes.size(), expected_matched_nodes.size());
  for (size_t i = 0; i < matched_nodes.size(); ++i) {
    AscendString node_name;
    matched_nodes[i].GetName(node_name);
    EXPECT_STREQ(node_name.GetString(), expected_matched_nodes[i].c_str());
  }
}
/**
 * pattern graph:    target graph:
 *
 *                       data
 *                       |   \
 *    data             abs1  abs2
 *   /   \              |      |
 *  exp  relu          exp   relu
 *                       \   /
 *                     netoutput
 */
// todo check later how can this ut work
TEST_F(UtestPatternMatcher, PatternInput_MultiConsumer_TargetNode_ProducerIsDiff_Miss) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto exp = EsExp(data, 0, 0, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(exp, 0);
  esb_graph->SetGraphOutput(relu, 1);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  // build target graph
  auto target_graph_builder = es::EsGraphBuilder("target_graph");
  auto target_esb_graph = target_graph_builder.GetCGraphBuilder();
  auto t_data = EsCreateGraphInput(target_esb_graph, 0);
  auto t_abs1 = EsAbs(t_data);
  auto t_abs2 = EsAbs(t_data);
  auto t_exp = EsExp(t_abs1, 0, 0, 0);
  auto t_relu = EsRelu(t_abs2);
  target_esb_graph->SetGraphOutput(t_exp, 0);
  target_esb_graph->SetGraphOutput(t_relu, 1);
  auto target_graph = target_graph_builder.BuildAndReset();

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(*target_graph));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 0);
}

/**
 * pattern graph:    target graph:
 *
 *     data                data
 *     |   \                 |
 *    abs1  relu           abs1
 *    |                    /  \
 *   exp                exp   relu
 *                       \   /
 *                       add
 *                        |
 *                     netoutput

*/
TEST_F(UtestPatternMatcher, 3Node_1Input_2Output_Miss) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto abs1 = EsAbs(data);
  auto exp = EsExp(abs1, 0, 0, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(exp, 0);
  esb_graph->SetGraphOutput(relu, 1);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph1));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 0);
}

/**
 * pattern0                      pattern1
 *      data    const             data
 *        |    /                   \
 *     reshape                    transdata  data
 *        |                          \        /
 *     transdata                      reshape
 *       |                              \
 *      out                            out
 */
TEST_F(UtestPatternMatcher, 2Patterns_Match) {
  // build pattern graph0
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);

  std::vector<int64_t> x_reshape_const_data({-1, 1, 256});
  std::vector<int64_t> x_reshape_shape({3});
  auto shape_const =
      EsCreateConstInt64(esb_graph, x_reshape_const_data.data(), x_reshape_shape.data(), x_reshape_shape.size());
  auto reshape = EsReshape(data, shape_const, 0, 0);
  auto transdata = EsTransData(reshape, "0", "29", 0, 0, 0);
  esb_graph->SetGraphOutput(transdata, 0);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  // build pattern graph1
  auto pattern_graph1 = es::EsGraphBuilder("pattern1");
  auto esb_graph1 = pattern_graph1.GetCGraphBuilder();
  auto transdata1 = EsTransData(EsCreateGraphInput(esb_graph1, 0), "0", "29", 0, 0, 0);
  auto reshape1 = EsReshape(transdata1, EsCreateGraphInput(esb_graph1, 1), 0, 0);
  esb_graph1->SetGraphOutput(reshape1, 0);
  auto graph1 = pattern_graph1.BuildAndReset();
  auto pattern1 = std::make_unique<Pattern>(std::move(*graph1));

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  PatternMatcher matcher1(std::move(pattern1), std::make_shared<Graph>(target_graph0));
  // dlog_setlevel(GE_MODULE_NAME, 0, 0);
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }
  while ((match = matcher1.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 2);
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(reshape->GetProducer()), "x_reshape");
  ExpectMatchedNodeEqualWith(match_ret[0], NodeAdapter::GNode2Node(transdata->GetProducer()), "transdata_4");
  ExpectMatchedNodeEqualWith(match_ret[1], NodeAdapter::GNode2Node(reshape1->GetProducer()), "y_reshape");
  ExpectMatchedNodeEqualWith(match_ret[1], NodeAdapter::GNode2Node(transdata1->GetProducer()), "transdata_17");
}

TEST_F(UtestPatternMatcher, InvalidPattern_ContrlEdgeInPattern_Miss) {
  auto compute_graph = gert::ShareGraph::SimpleVariableAssignGraph("TMP");
  auto graph = GraphUtilsEx::CreateGraphFromComputeGraph(compute_graph);
  auto pattern = std::make_unique<Pattern>(std::move(graph));

  gert::GertRuntimeStub runtime_stub;
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  EXPECT_EQ(matcher.MatchNext(), nullptr);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "has control edge") >= 0);
}

TEST_F(UtestPatternMatcher, InvalidPattern_SubgraphInPattern_Miss) {
  auto compute_graph = gert::ShareGraph::IfGraph();
  auto graph = GraphUtilsEx::CreateGraphFromComputeGraph(compute_graph);
  auto pattern = std::make_unique<Pattern>(std::move(graph));

  gert::GertRuntimeStub runtime_stub;
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  EXPECT_EQ(matcher.MatchNext(), nullptr);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "It has subgraph") >= 0);
}

TEST_F(UtestPatternMatcher, InvalidPattern_DynamicInputNodeInPattern_Miss) {
  auto compute_graph = gert::ShareGraph::ConcatV2ConstDependencyGraph();
  auto graph = GraphUtilsEx::CreateGraphFromComputeGraph(compute_graph);
  auto pattern = std::make_unique<Pattern>(std::move(graph));

  gert::GertRuntimeStub runtime_stub;
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  EXPECT_EQ(matcher.MatchNext(), nullptr);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "is dynamic input") >= 0);
}

TEST_F(UtestPatternMatcher, InvalidPattern_DynamicOutputNodeInPattern_Miss) {
  auto compute_graph = gert::ShareGraph::GroupedMatMulAllReduceSingleGraph();
  auto graph = GraphUtilsEx::CreateGraphFromComputeGraph(compute_graph);
  auto pattern = std::make_unique<Pattern>(std::move(graph));

  gert::GertRuntimeStub runtime_stub;
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  EXPECT_EQ(matcher.MatchNext(), nullptr);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "is dynamic output") >= 0);
}

/**
 * 该测试用例中的pattern，add_layer_norm共4个输出，其中后3个作为pattern的输出
 *  pattern:
 *     data0  data1           data3   data4
 *                              \     /
 *                     data2    add0
 *                        \      /
 *                          add
 *                           |
 *        data0  data1     cast1
 *            \     \      /
 *             addlayernorm
 *              /   |  |  |
 *           cast2  |  |  |
 *              \   |  | /
 *               netoutput
 */
TEST_F(UtestPatternMatcher, PatternOutNode_PartialOutputAnchorsAsPatternOutput_Match) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data0 = EsCreateGraphInput(esb_graph, 0);
  auto data1 = EsCreateGraphInput(esb_graph, 1);
  auto data2 = EsCreateGraphInput(esb_graph, 2);
  auto data3 = EsCreateGraphInput(esb_graph, 3);
  auto data4 = EsCreateGraphInput(esb_graph, 4);
  auto add = EsAdd(data2, EsAdd(data3, data4));
  auto cast1 = EsCast(add, DT_FLOAT);
  auto add_layer_norm =
      EsAddLayerNorm(data0, data1, cast1, EsCreateScalarInt32(esb_graph, 1), EsCreateScalarInt32(esb_graph, 1), 0, 0);
  auto cast2 = EsCast(add_layer_norm.x, DT_FLOAT);
  esb_graph->SetGraphOutput(cast2, 0);
  esb_graph->SetGraphOutput(add_layer_norm.mean, 1);
  esb_graph->SetGraphOutput(add_layer_norm.rstd, 2);
  esb_graph->SetGraphOutput(add_layer_norm.x, 3);
  auto graph = pattern_graph.BuildAndReset();

  // build target graph
  ComputeGraphPtr target_graph = MakeShared<ComputeGraph>("target_graph");
  GraphUtils::CopyComputeGraph(GraphUtilsEx::GetComputeGraph(*graph), target_graph);
  auto pattern = std::make_unique<Pattern>(std::move(*graph));
  PatternMatcher matcher(std::move(pattern), GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_graph));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 1);
}

/**
 * 该测试用例中的pattern，add_layer_norm共4个输出，其中后3个作为pattern的输出
 *  pattern:
 *     data0  data1           data3   data4
 *                              \     /
 *                     data2    add0
 *                        \      /
 *                          add
 *                           |
 *        data0  data1     cast1
 *            \     \      /
 *             addlayernorm
 *              /   |  |  |
 *           cast2  |  |  |
 *              \   |  | /
 *               netoutput
 */
TEST_F(UtestPatternMatcher, PatternOutNode_PartialOutputAnchorsAsPatternOutput_EnableIrAttrMatch_Match) {
  // build pattern graph
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data0 = EsCreateGraphInput(esb_graph, 0);
  auto data1 = EsCreateGraphInput(esb_graph, 1);
  auto data2 = EsCreateGraphInput(esb_graph, 2);
  auto data3 = EsCreateGraphInput(esb_graph, 3);
  auto data4 = EsCreateGraphInput(esb_graph, 4);
  auto add = EsAdd(data2, EsAdd(data3, data4));
  auto cast1 = EsCast(add, DT_FLOAT);
  auto add_layer_norm =
      EsAddLayerNorm(data0, data1, cast1, EsCreateScalarInt32(esb_graph, 1), EsCreateScalarInt32(esb_graph, 1), 0, 0);
  auto cast2 = EsCast(add_layer_norm.x, DT_FLOAT);
  esb_graph->SetGraphOutput(cast2, 0);
  esb_graph->SetGraphOutput(add_layer_norm.mean, 1);
  esb_graph->SetGraphOutput(add_layer_norm.rstd, 2);
  esb_graph->SetGraphOutput(add_layer_norm.x, 3);
  auto graph = pattern_graph.BuildAndReset();

  // build target graph
  ComputeGraphPtr target_graph = MakeShared<ComputeGraph>("target_graph");
  GraphUtils::CopyComputeGraph(GraphUtilsEx::GetComputeGraph(*graph), target_graph);
  auto pattern = std::make_unique<Pattern>(std::move(*graph));
  PatternMatcher matcher(std::move(pattern), GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_graph));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 1);
}

/**
 * 该测试用例中的pattern，add_layer_norm共4个输出，其中后3个作为pattern的输出
 *  pattern:
 *     data0  data1           data3   data4
 *                              \     /
 *                     data2    add0
 *                        \      /
 *                          add
 *                           |
 *        data0  data1     cast1
 *            \     \      /
 *             addlayernorm
 *              /   |  |  |
 *           cast2  |  |  |
 *              \   |  | /
 *               netoutput
 */
TEST_F(UtestPatternMatcher, PatternOutNode_PartialOutputAnchorsAsPatternOutput_EnableIrAttrMatch_AttrValueMiss) {
  // build pattern graph
  auto pattern_graph = BuildPartialOutputAnchorsAsPatternOutputGraph(DT_FLOAT);
  // build target graph
  auto target_graph = BuildPartialOutputAnchorsAsPatternOutputGraph(DT_INT64);

  auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph));
  auto matcher_config = PatternMatcherConfigBuilder().EnableIrAttrMatch().Build();
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(*target_graph), std::move(matcher_config));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 0);
  // todo check log
}
/**
   target graph:        pattern:

    data                  data
     |                     |
    abs1                  abs1
     /  \                  |
    exp   relu            relu
      \   /                |
      add                 netoutput
       |
      abs2
       |
      relu2
       |
    netoutput
*
*
*/
TEST_F(UtestPatternMatcher, InvalidBoundary_NotSelfContained_Miss) {
  // build target graph
  auto target_graph_builder = es::EsGraphBuilder("target");
  auto target_esb_graph = target_graph_builder.GetCGraphBuilder();
  auto data_target = EsCreateGraphInput(target_esb_graph, 0);
  auto abs1_target = EsAbs(data_target);
  auto relu_target = EsRelu(abs1_target);
  auto exp_target = EsExp(abs1_target, 0, 0, 0);
  auto add_target = EsAdd(exp_target, relu_target);
  auto abs2_target = EsAbs(add_target);
  auto relu2_target = EsRelu(abs2_target);
  target_esb_graph->SetGraphOutput(relu2_target, 0);
  ComputeGraphPtr target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph_builder.BuildAndReset());
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build pattern graph
  auto pattern_graph_builder = es::EsGraphBuilder("pattern");
  auto pattern_esb_graph = pattern_graph_builder.GetCGraphBuilder();
  auto data_pattern = EsCreateGraphInput(pattern_esb_graph, 0);
  auto abs1 = EsAbs(data_pattern);
  auto relu = EsRelu(abs1);
  pattern_esb_graph->SetGraphOutput(relu, 0);
  auto pattern_graph = pattern_graph_builder.BuildAndReset();

  auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph));
  PatternMatcher matcher(std::move(pattern), target_graph);
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 1);
}

/**
   target graph:        pattern:

      data                  data
        |                     |
       abs1                 abs1
      /  \                   |
    exp   relu             relu
      \   /                  |
       add                 netoutput
       |
    netoutput
*
*
*/
TEST_F(UtestPatternMatcher, InvalidBoundary_ForceSelfContained_Match) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build pattern graph
  auto pattern_graph_builder = es::EsGraphBuilder("pattern");
  auto pattern_esb_graph = pattern_graph_builder.GetCGraphBuilder();
  auto data_pattern = EsCreateGraphInput(pattern_esb_graph, 0);
  auto abs1 = EsAbs(data_pattern);
  auto relu = EsRelu(abs1);
  pattern_esb_graph->SetGraphOutput(relu, 0);
  pattern_esb_graph->SetGraphOutput(abs1, 1);
  auto pattern_graph = pattern_graph_builder.BuildAndReset();

  auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph));
  PatternMatcher matcher(std::move(pattern), target_graph);
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  // dlog_setlevel(GE_MODULE_NAME, 0, 0);
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), 1);
}

/**
 * 复现并验证 MatchNext 多输出场景下的循环退出 bug 修复。
 *
 * pattern graph:              target graph (4 个完整实例 + 1 个 decoy exp):
 *
 *      data                    data_i           ...            data_decoy
 *       |                        |                                 |
 *      abs1                    abs_i                             exp_decoy  (无 abs，分支匹配失败)
 *     /    \                   /    \
 *   exp    relu             exp_i  relu_i
 *   (o0)   (o1)               \     /
 *                              add_i
 *                                |
 *                            netoutput
 *
 * 第 0 个输出(exp)的 producer 有 5 个(exp_0..3 + exp_decoy)，第 1 个输出(relu)的 producer 有 4 个，
 * 且 relu 以实例逆序创建，与 exp 的候选顺序错位。修复前次输出游标跨主坐标不重置且耗尽即 return nullptr，
 * 只能匹配到 1 个实例；修复后应匹配出全部 4 个完整实例。
 */
TEST_F(UtestPatternMatcher, MultiOutput_Output0MoreProducersThanOutput1_AllMatched) {
  // build pattern graph: data -> abs1 -> {exp(o0), relu(o1)}
  auto pattern_graph = es::EsGraphBuilder("pattern");
  auto esb_pattern = pattern_graph.GetCGraphBuilder();
  auto p_data = EsCreateGraphInput(esb_pattern, 0);
  auto p_abs1 = EsAbs(p_data);
  auto p_exp = EsExp(p_abs1, 0, 0, 0);
  auto p_relu = EsRelu(p_abs1);
  esb_pattern->SetGraphOutput(p_exp, 0);
  esb_pattern->SetGraphOutput(p_relu, 1);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));

  // build target graph
  constexpr int kInstanceNum = 4;
  auto target_graph_builder = es::EsGraphBuilder("target");
  auto esb_target = target_graph_builder.GetCGraphBuilder();
  std::vector<EsCTensorHolder *> t_abs;
  std::vector<EsCTensorHolder *> t_exp;
  // 先按实例顺序创建 abs 与 exp
  for (int i = 0; i < kInstanceNum; ++i) {
    auto data_i = EsCreateGraphInput(esb_target, i);
    auto abs_i = EsAbs(data_i);
    t_abs.emplace_back(abs_i);
    t_exp.emplace_back(EsExp(abs_i, 0, 0, 0));
  }
  // relu 以实例逆序创建，使 output1 候选顺序与 output0 错位
  std::vector<EsCTensorHolder *> t_relu(kInstanceNum, nullptr);
  for (int i = kInstanceNum - 1; i >= 0; --i) {
    t_relu[i] = EsRelu(t_abs[i]);
  }
  // 每个实例 exp/relu 汇聚到 add 再到 netoutput，保证子图边界自洽
  for (int i = 0; i < kInstanceNum; ++i) {
    auto add_i = EsAdd(t_exp[i], t_relu[i]);
    esb_target->SetGraphOutput(add_i, i);
  }
  // 额外的 decoy exp：输入直接来自 data，没有 abs，分支匹配会失败，使 output0 的 producer 达到 5 个
  auto decoy_data = EsCreateGraphInput(esb_target, kInstanceNum);
  auto decoy_exp = EsExp(decoy_data, 0, 0, 0);
  esb_target->SetGraphOutput(decoy_exp, kInstanceNum);
  auto target_graph = target_graph_builder.BuildAndReset();

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(*target_graph));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }

  EXPECT_EQ(match_ret.size(), static_cast<size_t>(kInstanceNum));
}

// ==================== 索引增量模式与全量重扫的双实现等价性验证 ====================
// 同图同 pattern 双实现（对外 PatternMatcher
// 全量重扫 vs 内部 PatternMatcherImpl + PassFusionIndex 注入）逐次比对 MatchNext 序列。
namespace {
// 生成一次匹配的稳定签名：pattern 节点名 → 匹配目标节点名 的有序对序列。ES 构建器对同一 DSL
// 两次构建产出的节点命名一致，签名跨 pattern 实例稳定，可用于双实现逐项比对。
std::string MatchSignatureOf(const std::unique_ptr<MatchResult> &match, const Pattern *pattern) {
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern->GetGraph());
  std::vector<std::string> pairs;
  for (const auto &p_node : pattern_compute_graph->GetDirectNode()) {
    GNode matched_node;
    if (match->GetMatchedNode(NodeAdapter::Node2GNode(p_node), matched_node) != SUCCESS) {
      continue;
    }
    const auto t_node = NodeAdapter::GNode2Node(matched_node);
    pairs.emplace_back(p_node->GetName() + "->" +
                       ((t_node == nullptr) ? std::string("null") : std::string(t_node->GetNamePtr())));
  }
  std::sort(pairs.begin(), pairs.end());
  std::string signature;
  for (const auto &pair : pairs) {
    signature += pair + ";";
  }
  return signature;
}

std::unique_ptr<Pattern> BuildMultiOutputAbsExpReluPattern(const char *graph_name) {
  auto pattern_graph = es::EsGraphBuilder(graph_name);
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto abs1 = EsAbs(data);
  auto exp = EsExp(abs1, 0, 0, 0);
  auto relu = EsRelu(abs1);
  esb_graph->SetGraphOutput(exp, 0);
  esb_graph->SetGraphOutput(relu, 1);
  auto graph = pattern_graph.BuildAndReset();
  return std::make_unique<Pattern>(std::move(*graph));
}

std::shared_ptr<Graph> BuildMultiOutputAbsExpReluTarget(const char *graph_name) {
  auto target_graph_builder = es::EsGraphBuilder(graph_name);
  auto esb_target = target_graph_builder.GetCGraphBuilder();
  for (int i = 0; i < 3; ++i) {
    auto data_i = EsCreateGraphInput(esb_target, i);
    auto abs_i = EsAbs(data_i);
    auto exp_i = EsExp(abs_i, 0, 0, 0);
    auto relu_i = EsRelu(abs_i);
    auto add_i = EsAdd(exp_i, relu_i);
    esb_target->SetGraphOutput(add_i, i);
  }
  // decoy：abs→exp 但无 relu，output0 候选多 1 个而 output1 无法配对
  auto decoy_data = EsCreateGraphInput(esb_target, 3);
  auto decoy_abs = EsAbs(decoy_data);
  auto decoy_exp = EsExp(decoy_abs, 0, 0, 0);
  esb_target->SetGraphOutput(decoy_exp, 3);
  return std::make_shared<Graph>(*target_graph_builder.BuildAndReset());
}
}  // namespace

/*
 * 双输出 pattern（abs→exp 与 abs→relu 共享 abs）：
 *                      data
 *                       abs1
 *                      /    \
 *                    exp    relu
 * 目标图含 3 个完整实例 + 1 个仅有 abs→exp 的 decoy（output0 有候选、output1 无对应实例，
 * 触发次输出回溯失败），验证索引模式两个输出各自水位增量收集与全量重扫的候选序列一致。
 */
TEST_F(UtestPatternMatcher, IndexMode_EquivalentToBaseline_MultiOutput) {
  const auto target_graph = BuildMultiOutputAbsExpReluTarget("p1_equiv_target");
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);

  // 对照实现：对外 PatternMatcher（每次 MatchNext 全图重扫）
  std::vector<std::string> baseline_seq;
  {
    auto pattern = BuildMultiOutputAbsExpReluPattern("p1_equiv_pattern");
    Pattern *pattern_raw = pattern.get();
    PatternMatcher matcher(std::move(pattern), target_graph);
    std::unique_ptr<MatchResult> match;
    while ((match = matcher.MatchNext()) != nullptr) {
      baseline_seq.emplace_back(MatchSignatureOf(match, pattern_raw));
    }
  }
  EXPECT_EQ(baseline_seq.size(), 3U);

  // 索引实现：PassFusionIndex + PatternMatcherImpl 注入（增量水位收集）
  std::vector<std::string> indexed_seq;
  {
    auto pattern = BuildMultiOutputAbsExpReluPattern("p1_equiv_pattern");
    Pattern *pattern_raw = pattern.get();
    PassFusionIndex fusion_index(target_compute_graph);
    PatternMatcherImpl matcher(pattern_raw, target_compute_graph, PatternMatcherConfigBuilder().Build(), &fusion_index);
    std::unique_ptr<MatchResult> match;
    while ((match = matcher.MatchNext()) != nullptr) {
      indexed_seq.emplace_back(MatchSignatureOf(match, pattern_raw));
    }
  }
  EXPECT_EQ(indexed_seq, baseline_seq);
}

// 单输出链式 pattern（data→abs→relu）多实例 + 无关类型节点干扰，验证索引模式的初始候选
// 收集与全图扫描顺序一致（匹配按图中实例顺序产出）。
TEST_F(UtestPatternMatcher, IndexMode_EquivalentToBaseline_ChainMultiInstance) {
  const auto build_pattern = []() {
    auto pattern_graph = es::EsGraphBuilder("p1_chain_pattern");
    auto esb_graph = pattern_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto abs1 = EsAbs(data);
    auto relu = EsRelu(abs1);
    esb_graph->SetGraphOutput(relu, 0);
    auto graph = pattern_graph.BuildAndReset();
    return std::make_unique<Pattern>(std::move(*graph));
  };
  const auto build_target = []() {
    auto target_graph_builder = es::EsGraphBuilder("p1_chain_target");
    auto esb_target = target_graph_builder.GetCGraphBuilder();
    for (int i = 0; i < 4; ++i) {
      auto data_i = EsCreateGraphInput(esb_target, i);
      auto abs_i = EsAbs(data_i);
      auto relu_i = EsRelu(abs_i);
      esb_target->SetGraphOutput(relu_i, i);
    }
    // 干扰类型节点：存在但永不匹配
    auto noise_data = EsCreateGraphInput(esb_target, 4);
    auto noise_exp = EsExp(noise_data, 0, 0, 0);
    esb_target->SetGraphOutput(noise_exp, 4);
    return std::make_shared<Graph>(*target_graph_builder.BuildAndReset());
  };
  const auto target_graph = build_target();
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);

  std::vector<std::string> baseline_seq;
  {
    auto pattern = build_pattern();
    Pattern *pattern_raw = pattern.get();
    PatternMatcher matcher(std::move(pattern), target_graph);
    std::unique_ptr<MatchResult> match;
    while ((match = matcher.MatchNext()) != nullptr) {
      baseline_seq.emplace_back(MatchSignatureOf(match, pattern_raw));
    }
  }
  EXPECT_EQ(baseline_seq.size(), 4U);

  std::vector<std::string> indexed_seq;
  {
    auto pattern = build_pattern();
    Pattern *pattern_raw = pattern.get();
    PassFusionIndex fusion_index(target_compute_graph);
    PatternMatcherImpl matcher(pattern_raw, target_compute_graph, PatternMatcherConfigBuilder().Build(), &fusion_index);
    std::unique_ptr<MatchResult> match;
    while ((match = matcher.MatchNext()) != nullptr) {
      indexed_seq.emplace_back(MatchSignatureOf(match, pattern_raw));
    }
  }
  EXPECT_EQ(indexed_seq, baseline_seq);
}

// pattern 侧预计算开（生产默认）vs 关（关闭后走原热路径逐次求值）
// vs 全量重扫——三方匹配序列逐项一致（等价性对照）。
TEST_F(UtestPatternMatcher, PrecalcMode_EquivalentToBaselineAndNoPrecalc) {
  const auto target_graph = BuildMultiOutputAbsExpReluTarget("p2_precalc_target");
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);

  // 对照：外部 PatternMatcher 全量重扫
  std::vector<std::string> baseline_seq;
  {
    auto pattern = BuildMultiOutputAbsExpReluPattern("p2_precalc_pattern");
    Pattern *pattern_raw = pattern.get();
    PatternMatcher matcher(std::move(pattern), target_graph);
    std::unique_ptr<MatchResult> match;
    while ((match = matcher.MatchNext()) != nullptr) {
      baseline_seq.emplace_back(MatchSignatureOf(match, pattern_raw));
    }
  }
  EXPECT_EQ(baseline_seq.size(), 3U);

  // 索引 + 预计算关闭（MatcherOptions.enable_precalc=false，走原热路径）
  std::vector<std::string> no_precalc_seq;
  {
    auto pattern = BuildMultiOutputAbsExpReluPattern("p2_precalc_pattern");
    Pattern *pattern_raw = pattern.get();
    PassFusionIndex fusion_index(target_compute_graph);
    PatternMatcherImpl matcher(pattern_raw, target_compute_graph, PatternMatcherConfigBuilder().Build(), &fusion_index,
                               MatcherOptions{false});
    std::unique_ptr<MatchResult> match;
    while ((match = matcher.MatchNext()) != nullptr) {
      no_precalc_seq.emplace_back(MatchSignatureOf(match, pattern_raw));
    }
  }
  EXPECT_EQ(no_precalc_seq, baseline_seq);

  // 索引 + 预计算开启（生产默认）
  std::vector<std::string> precalc_seq;
  {
    auto pattern = BuildMultiOutputAbsExpReluPattern("p2_precalc_pattern");
    Pattern *pattern_raw = pattern.get();
    PassFusionIndex fusion_index(target_compute_graph);
    PatternMatcherImpl matcher(pattern_raw, target_compute_graph, PatternMatcherConfigBuilder().Build(), &fusion_index,
                               MatcherOptions{true});
    std::unique_ptr<MatchResult> match;
    while ((match = matcher.MatchNext()) != nullptr) {
      precalc_seq.emplace_back(MatchSignatureOf(match, pattern_raw));
    }
  }
  EXPECT_EQ(precalc_seq, baseline_seq);
}

namespace {
NodePtr FindFirstNodeByType(const ComputeGraphPtr &compute_graph, const std::string &node_type) {
  for (const auto &node : compute_graph->GetDirectNode()) {
    if (node->GetType() == node_type) {
      return node;
    }
  }
  return nullptr;
}

size_t CountNodesWithId(const ComputeGraphPtr &compute_graph, int64_t node_id) {
  size_t count = 0U;
  for (const auto &node : compute_graph->GetDirectNode()) {
    if (node->GetOpDescBarePtr()->GetId() == node_id) {
      ++count;
    }
  }
  return count;
}
}  // namespace

// 拥有形态的 matcher 只在首次 Initialize 时排序一次：排序会把节点 id 刷成拓扑序号，
// 把 id 改写为哨兵值后再次 MatchNext 不应覆盖哨兵值。
TEST_F(UtestPatternMatcher, PatternGraphTopoSort_ExecutedOnceForOwnedMatcher) {
  constexpr int64_t kSentinelId = 987654321L;
  auto pattern = BuildMultiOutputAbsExpReluPattern("p2_sort_once_pattern");
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern->GetGraph());
  ASSERT_NE(pattern_compute_graph, nullptr);

  auto target_builder = es::EsGraphBuilder("p2_sort_once_target");
  auto esb_target = target_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_target, 0);
  auto abs = EsAbs(data);
  auto exp = EsExp(abs, 0, 0, 0);
  auto relu = EsRelu(abs);
  auto add = EsAdd(exp, relu);
  esb_target->SetGraphOutput(add, 0);
  auto target_graph = target_builder.BuildAndReset();

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(*target_graph));
  EXPECT_NE(matcher.MatchNext(), nullptr);  // 首次 Initialize 完成排序

  const auto node_count = pattern_compute_graph->GetDirectNodesSize();
  ASSERT_GT(node_count, 0U);
  for (const auto &node : pattern_compute_graph->GetDirectNode()) {
    node->GetOpDescBarePtr()->SetId(kSentinelId);
  }
  (void)matcher.MatchNext();  // 已初始化，不再排序
  EXPECT_EQ(CountNodesWithId(pattern_compute_graph, kSentinelId), node_count);
}

// side index 按 pattern 当前定义构建：CaptureTensor 后重新构建的索引包含最新捕获表。
TEST_F(UtestPatternMatcher, BuildPatternSideIndex_UsesLatestCapturedTensors) {
  auto pattern = BuildMultiOutputAbsExpReluPattern("p2_capture_invalidate_pattern");
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern->GetGraph());
  ASSERT_NE(pattern_compute_graph, nullptr);
  const auto abs_node = FindFirstNodeByType(pattern_compute_graph, "Abs");
  ASSERT_NE(abs_node, nullptr);
  const auto abs_out_anchor = abs_node->GetOutDataAnchor(0);
  ASSERT_NE(abs_out_anchor, nullptr);

  auto index = BuildPatternSideIndex(*pattern);
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->GetCapturedSize(), 0U);
  EXPECT_FALSE(index->IsCapturedAnchor(abs_out_anchor));

  pattern->CaptureTensor({NodeAdapter::Node2GNode(abs_node), 0});
  index = BuildPatternSideIndex(*pattern);
  ASSERT_NE(index, nullptr);
  EXPECT_EQ(index->GetCapturedSize(), 1U);
  EXPECT_TRUE(index->IsCapturedAnchor(abs_out_anchor));
}

// 匹配上下文守卫在构造 MatchResult 的瞬间设置当前 pattern 的 side index，离开作用域后恢复原上下文。
TEST_F(UtestPatternMatcher, PatternMatchContextGuard_RestoresPreviousContext) {
  auto pattern = BuildMultiOutputAbsExpReluPattern("p2_context_pattern");
  auto index = BuildPatternSideIndex(*pattern);
  ASSERT_NE(index, nullptr);
  auto &context = GetPatternMatchContext();
  context.pattern = nullptr;
  context.side_index = nullptr;
  {
    PatternMatchContextGuard guard(pattern.get(), index);
    EXPECT_EQ(GetPatternMatchContext().pattern, pattern.get());
    EXPECT_EQ(GetPatternMatchContext().side_index.get(), index.get());
  }
  EXPECT_EQ(GetPatternMatchContext().pattern, nullptr);
  EXPECT_EQ(GetPatternMatchContext().side_index, nullptr);
}

// side index 构建只读 pattern，可由多个线程并发执行；各线程得到独立但内容一致的索引。
TEST_F(UtestPatternMatcher, PatternSideIndex_ConcurrentBuildIsSafe) {
  auto pattern = BuildMultiOutputAbsExpReluPattern("p2_side_index_concurrent_pattern");
  Pattern *pattern_raw = pattern.get();
  constexpr int32_t kThreadNum = 8;
  std::vector<std::shared_ptr<const PatternSideIndex>> indexes(kThreadNum);
  std::vector<std::thread> workers;
  std::atomic<bool> start{false};
  for (int32_t i = 0; i < kThreadNum; ++i) {
    workers.emplace_back([pattern_raw, &indexes, &start, i]() {
      while (!start.load()) {
        std::this_thread::yield();
      }
      indexes[i] = BuildPatternSideIndex(*pattern_raw);
    });
  }
  start.store(true);
  for (auto &worker : workers) {
    worker.join();
  }
  for (const auto &index : indexes) {
    ASSERT_NE(index, nullptr);
    EXPECT_EQ(index->GetCapturedSize(), indexes[0]->GetCapturedSize());
  }
}

// 多输出快路径尝试失败时直接返回，不再回退全量枚举；边界不合法的匹配不得产出结果。
TEST_F(UtestPatternMatcher, MultiOutput_FastPathFailureReturnsNoMatch) {
  auto pattern = BuildMultiOutputAbsExpReluPattern("p2_fast_fail_pattern");
  auto target_builder = es::EsGraphBuilder("p2_fast_fail_target");
  auto esb_target = target_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_target, 0);
  auto abs = EsAbs(data);
  auto exp = EsExp(abs, 0, 0, 0);
  auto relu = EsRelu(abs);
  auto add = EsAdd(exp, relu);
  esb_target->SetGraphOutput(add, 0);
  // abs 的输出还额外喂给一个未声明为 pattern 输出的节点，使匹配边界不合法。
  auto extra_abs = EsAbs(abs);
  esb_target->SetGraphOutput(extra_abs, 1);
  auto target_graph = target_builder.BuildAndReset();

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(*target_graph));
  EXPECT_EQ(matcher.MatchNext(), nullptr);
}

// 多输出快路径失败只做一次 boundary 校验，验证不再回退重复搜索。
TEST_F(UtestPatternMatcher, MultiOutput_FastPathFailureValidatesBoundaryOnce) {
  auto pattern = BuildMultiOutputAbsExpReluPattern("p2_fast_fail_count_pattern");
  auto target_builder = es::EsGraphBuilder("p2_fast_fail_count_target");
  auto esb_target = target_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_target, 0);
  auto abs = EsAbs(data);
  auto exp = EsExp(abs, 0, 0, 0);
  auto relu = EsRelu(abs);
  auto add = EsAdd(exp, relu);
  esb_target->SetGraphOutput(add, 0);
  auto extra_abs = EsAbs(abs);
  esb_target->SetGraphOutput(extra_abs, 1);
  auto target_graph = target_builder.BuildAndReset();
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);
  ASSERT_NE(target_compute_graph, nullptr);

  std::atomic<uint64_t> validation_count{0};
  PassFusionIndex fusion_index(target_compute_graph);
  PatternMatcherImpl matcher(pattern.get(), target_compute_graph, PatternMatcherConfigBuilder().Build(), &fusion_index,
                             MatcherOptions{true, &validation_count});
  EXPECT_EQ(matcher.MatchNext(), nullptr);
  EXPECT_EQ(validation_count.load(), 1U);
}

// NetOutput 输入未连接时 pattern 非法：匹配入口必须返回失败，不能解引用空锚点。
TEST_F(UtestPatternMatcher, InvalidPattern_UnconnectedNetOutputInput_Miss) {
  auto pattern_graph = es::EsGraphBuilder("invalid_unconnected_output");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(relu, 0);
  auto graph = pattern_graph.BuildAndReset();
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  ASSERT_NE(pattern_compute_graph, nullptr);
  const auto netoutput = pattern_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
  NodePtr relu_node;
  for (const auto &node : pattern_compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), "Relu") == 0) {
      relu_node = node;
    }
  }
  ASSERT_NE(netoutput, nullptr);
  ASSERT_NE(relu_node, nullptr);
  ASSERT_EQ(GraphUtils::RemoveEdge(relu_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0)), GRAPH_SUCCESS);

  auto pattern = std::make_unique<Pattern>(std::move(*graph));
  gert::GertRuntimeStub runtime_stub;
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph0));
  EXPECT_EQ(matcher.MatchNext(), nullptr);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "unconnected NetOutput input") >= 0);
}

// 开启 IR 属性匹配时，多个 matcher 共享同一 pattern：pattern 侧 IR 恢复在匹配前完成，
// 匹配阶段只读，两个线程均应得到正确匹配结果。
TEST_F(UtestPatternMatcher, IrAttrMatch_ConcurrentSharedPattern) {
  // 先确认单线程下该图在开启 IR 属性匹配时可以命中
  {
    auto single_pattern = std::make_unique<Pattern>(std::move(*BuildIrAttrSharedGraph("ir_attr_single_pattern")));
    auto single_target = BuildIrAttrSharedGraph("ir_attr_single_target");
    PatternMatcher single_matcher(std::move(single_pattern), std::make_shared<Graph>(*single_target),
                                  PatternMatcherConfigBuilder().EnableIrAttrMatch().Build());
    EXPECT_NE(single_matcher.MatchNext(), nullptr);
  }

  auto pattern_graph = BuildIrAttrSharedGraph("ir_attr_shared_pattern");
  auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph));
  Pattern *pattern_raw = pattern.get();
  // 与生产路径一致：共享前完成排序、IR 定义恢复和 side index 构建，匹配阶段只读。
  ASSERT_EQ(SortPatternGraph(*pattern), SUCCESS);
  ASSERT_EQ(RecoverPatternIrDefinitions(*pattern), SUCCESS);
  const auto shared_side_index = BuildPatternSideIndex(*pattern);
  ASSERT_NE(shared_side_index, nullptr);
  std::atomic<int32_t> match_count{0};
  std::vector<std::thread> workers;
  for (int32_t i = 0; i < 2; ++i) {
    workers.emplace_back([pattern_raw, &shared_side_index, &match_count]() {
      auto target_graph = BuildIrAttrSharedGraph("ir_attr_shared_target");
      const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);
      auto config = PatternMatcherConfigBuilder().EnableIrAttrMatch().Build();
      PatternMatcherImpl matcher(pattern_raw, target_compute_graph, std::move(config), nullptr, MatcherOptions(),
                                 shared_side_index);
      if (matcher.Initialize() == SUCCESS) {
        const auto match = matcher.MatchNext();
        if (match != nullptr) {
          ++match_count;
        }
      }
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
  EXPECT_EQ(match_count.load(), 2);
}

// 开启 IR 属性匹配时，次输出快路径不得把类型不同的已映射节点当作命中。
// pattern 的次输出节点 Relu 在逆向遍历输出 0 时被映射到目标图中类型为 Sigmoid 的节点
// （两者 IR 属性都为空），基线候选桶按类型筛选不会命中；快路径复用前需补类型校验。
TEST_F(UtestPatternMatcher, IrAttrMatch_SecondaryOutputSkipsMappedNodeWithDifferentType) {
  // pattern: Data -> Relu -> Add，输出 0 为 Add，输出 1 为 Relu
  auto pattern_builder = es::EsGraphBuilder("ir_attr_secondary_output_pattern");
  auto pattern_esb = pattern_builder.GetCGraphBuilder();
  auto pattern_data = EsCreateGraphInput(pattern_esb, 0);
  auto pattern_relu = EsRelu(pattern_data);
  auto pattern_add = EsAdd(pattern_relu, pattern_data);
  pattern_esb->SetGraphOutput(pattern_add, 0);
  pattern_esb->SetGraphOutput(pattern_relu, 1);
  auto pattern = std::make_unique<Pattern>(std::move(*pattern_builder.BuildAndReset()));

  // target: Data -> Sigmoid -> Add，Relu 的位置替换为类型不同的 Sigmoid
  auto target_builder = es::EsGraphBuilder("ir_attr_secondary_output_target");
  auto target_esb = target_builder.GetCGraphBuilder();
  auto target_data = EsCreateGraphInput(target_esb, 0);
  auto target_sigmoid = EsSigmoid(target_data);
  auto target_add = EsAdd(target_sigmoid, target_data);
  target_esb->SetGraphOutput(target_add, 0);

  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(std::move(*target_builder.BuildAndReset())),
                         PatternMatcherConfigBuilder().EnableIrAttrMatch().Build());
  EXPECT_EQ(matcher.MatchNext(), nullptr);
}
}  // namespace fusion
}  // namespace ge
