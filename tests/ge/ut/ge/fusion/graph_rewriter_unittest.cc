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
#include <regex>
#include <unordered_set>
#include "common/share_graph.h"
#include "es_ge_test_ops_c.h"
#include "es_ge_test_ops.h"
#include "stub/gert_runtime_stub.h"

#include <functional>
#include <unordered_set>
#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/constant_utils.h"
#include "common/topo_checker.h"
#include "graph/debug/ge_attr_define.h"

#include "ge/fusion/graph_rewriter.h"
#include "graph/utils/node_utils.h"
#include "graph/fusion/fusion_pass_internal.h"
#include "register/graph_optimizer/fusion_common/fusion_statistic_recorder.h"

namespace ge {
namespace fusion {
namespace {
using AnchorDesc = std::pair<NodePtr, int64_t>;
SubgraphBoundary BuildBoundary(const std::vector<std::vector<AnchorDesc>> &inputs,
                               const std::vector<AnchorDesc> &outputs) {
  SubgraphBoundary boundary;
  size_t i = 0u;
  for (const auto &in_anchors : inputs) {
    SubgraphInput subgraph_input;
    for (const auto &in_anchor : in_anchors) {
      subgraph_input.AddInput({NodeAdapter::Node2GNode(in_anchor.first), in_anchor.second});
    }
    boundary.AddInput(i, std::move(subgraph_input));
    ++i;
  }
  i = 0u;
  for (const auto &out_anchor : outputs) {
    SubgraphOutput subgraph_output;
    subgraph_output.SetOutput({NodeAdapter::Node2GNode(out_anchor.first), out_anchor.second});
    boundary.AddOutput(i, std::move(subgraph_output));
    ++i;
  }
  return boundary;
}

// BuildStaticAbsReluExpAddNodeGraph 中 abs1 的替换边界：输入取 abs1 第 0 路输出，输出为 exp/relu 两个消费者
SubgraphBoundary BuildAbs1Boundary(const ComputeGraphPtr &target) {
  for (const auto &node : target->GetDirectNode()) {
    if (node->GetName() == "abs1") {
      const auto out_nodes = node->GetOutDataNodes();
      return BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
    }
  }
  return SubgraphBoundary();
}

// 单输入单输出节点的替换边界：边界内只有该节点，输入取其第 0 路输入（生产者在边界外），
// 输出取其第 0 路输出（消费者在边界外）
SubgraphBoundary BuildSingleIoNodeBoundary(const ComputeGraphPtr &target, const char *node_name) {
  for (const auto &node : target->GetDirectNode()) {
    if (node->GetName() != node_name) {
      continue;
    }
    SubgraphBoundary boundary;
    SubgraphInput subgraph_input;
    subgraph_input.AddInput({NodeAdapter::Node2GNode(node), 0});
    boundary.AddInput(0, std::move(subgraph_input));
    SubgraphOutput subgraph_output;
    subgraph_output.SetOutput({NodeAdapter::Node2GNode(node), 0});
    boundary.AddOutput(0, std::move(subgraph_output));
    return boundary;
  }
  return SubgraphBoundary();
}

// 两输出替换图：同一个输入分别经 Relu、Abs 输出
std::unique_ptr<Graph> BuildReluAbsReplaceGraph() {
  auto builder = es::EsGraphBuilder("replace");
  auto esb_graph = builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto relu = EsRelu(data);
  auto abs = EsAbs(data);
  esb_graph->SetGraphOutput(relu, 0);
  esb_graph->SetGraphOutput(abs, 1);
  return builder.BuildAndReset();
}

// 轻量结构签名：节点表顺序 + 每个节点的类型、数据边出度、控制边出度
std::vector<std::string> GetNodeTypeOutDegreeSignature(const ComputeGraphPtr &graph) {
  std::vector<std::string> signature;
  for (const auto &node : graph->GetDirectNode()) {
    signature.emplace_back(std::string(node->GetTypePtr()) + ":" + std::to_string(node->GetOutDataNodesSize()) + ":" +
                           std::to_string(node->GetOutControlNodesSize()));
  }
  return signature;
}
}  // namespace
class UtestMatchReplacer : public testing::Test {
 public:
  static void SetUpTestSuite() {}
  static void TearDownTestSuite() {}
};

/**
   target graph:            boundary not include exp

        data
         |                    |
       abs1                  abs1
       /  \                   |
    exp   relu               relu
      \   /                   |
      add
       |
     netoutput
 *
 *
 */
TEST_F(UtestMatchReplacer, InvalidBoundary_NotSelfContained) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // build boundary
  NodePtr abs, relu;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "Abs") {
      abs = node;
    }
    if (node->GetType() == "Relu") {
      relu = node;
    }
  }
  SubgraphBoundary subgraph = BuildBoundary({{{abs, 0}}}, {{relu, 0}});
  gert::GertRuntimeStub runtime_stub;
  EXPECT_NE(SubgraphRewriter::Replace(subgraph, *replace_graph), SUCCESS);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "Boundary is not self contained") >= 0);
}

/**
   target graph:            boundary not include exp

    data                   add
     |                     |
    abs1                  netoutput
   /  \
 exp   relu
   \   /
    add
    |
  netoutput

*/
TEST_F(UtestMatchReplacer, InvalidBoundary_HasMultiOwnerGraph) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  ComputeGraphPtr target_compute_graph1 = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph1 = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // build boundary
  // build boundary
  NodePtr abs, relu, exp;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "Abs") {
      abs = node;
    }
    if (node->GetType() == "Exp") {
      exp = node;
    }
  }
  for (const auto &node : target_compute_graph1->GetDirectNode()) {
    if (node->GetType() == "Relu") {
      relu = node;
    }
  }
  SubgraphBoundary subgraph = BuildBoundary({{{abs, 0}}}, {{relu, 0}, {exp, 0}});

  gert::GertRuntimeStub runtime_stub;
  EXPECT_NE(SubgraphRewriter::Replace(subgraph, *replace_graph), SUCCESS);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(
                  DLOG_ERROR, "as output node of boundary, is not in same graph with others") >= 0);
}

/**
 *  1 to 1
 * single node match
 *      data
 *        |
 *     transdata     => relu
 *        |
 *       out
 */
TEST_F(UtestMatchReplacer, SingleNode_1Input_1Output_Replace) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "tests");

  // build replacement graph
  auto replace_graph = es::EsGraphBuilder("pattern");
  auto esb_graph = replace_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(relu, 0);
  auto graph = replace_graph.BuildAndReset();
  auto replace_compute_graph = GraphUtilsEx::GetComputeGraph(*graph.get());

  // build boundary
  std::vector<SubgraphBoundary> subgraphs;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() != TRANSDATA) {
      continue;
    }
    // set stream label on transdata
    AttrUtils::SetStr(node->GetOpDesc(), public_attr::USER_STREAM_LABEL, "test_label");
    auto boundary = BuildBoundary({{{node, 0}}}, {{node, 0}});
    subgraphs.emplace_back(std::move(boundary));
  }
  for (const auto &boundary : subgraphs) {
    EXPECT_EQ(SubgraphRewriter::Replace(boundary, *graph), SUCCESS);
  }
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "after_replace");

  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "DynamicRNNV3") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Relu"}, {CONSTANT}, {CONSTANT}, {"Relu"}, {"Relu"}, {CONSTANT}}),
                "success");
      EXPECT_EQ(checker.StrictConnectTo(0, {{"Relu"}}), "success");
      EXPECT_EQ(checker.StrictConnectTo(1, {{"Relu"}}), "success");
      EXPECT_EQ(checker.StrictConnectTo(2, {{"Relu"}}), "success");
    }
    if (node->GetName() == "x_reshape") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectTo(0, {{"Relu"}}), "success");
    }
    if (node->GetName() == "y_reshape") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Relu"}, {CONSTANT}}), "success");
    }
    if (node->GetType() == "Relu") {
      std::cout << node->GetName() << std::endl;
      // check attr
      std::vector<std::string> origin_types;
      const bool has_origin_op_attr =
          ge::AttrUtils::GetListStr(node->GetOpDesc(), ATTR_NAME_DATA_DUMP_ORIGIN_OP_TYPES, origin_types);
      EXPECT_TRUE(has_origin_op_attr);
      EXPECT_TRUE(origin_types.size() == 1);
      EXPECT_STREQ(origin_types[0].c_str(), TRANSDATA);

      std::string user_stream_label;
      const bool has_inherited_attr =
          ge::AttrUtils::GetStr(node->GetOpDesc(), public_attr::USER_STREAM_LABEL, user_stream_label);
      EXPECT_TRUE(has_inherited_attr);
      EXPECT_STREQ(user_stream_label.c_str(), "test_label");
    }
  }
}

/**
 *      data    const           data   const
 *        |    /                  |     /
 *     reshape                    add
 *        |             =>         |
 *     transdata                 relu
 *       |                         |
 *      out                       out
 */
TEST_F(UtestMatchReplacer, TwoNode_2Input_1Output_WithConst_Replace) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build replacement
  std::vector<int64_t> x_reshape_const_data({-1, 1, 256});
  std::vector<int64_t> x_reshape_shape({3});
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto add_const = EsCreateConstInt64(replace_esb_graph, x_reshape_const_data.data(), x_reshape_shape.data(),
                                      x_reshape_shape.size());
  auto add_tensor = EsAdd(EsCreateGraphInput(replace_esb_graph, 0), add_const);
  replace_esb_graph->SetGraphOutput(EsRelu(add_tensor), 0);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // build boundary
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "LSTM");
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "x_reshape") {
      continue;
    }
    auto transdata = *node->GetOutDataNodes().begin();
    EXPECT_EQ(transdata->GetType(), TRANSDATA);
    boundary = BuildBoundary({{{node, 0}, {node, 1}}}, {{transdata, 0}});
  }

  // replace
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "before_replace_add");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "after_replace_add");

  // check replace result
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "DynamicRNNV3") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Relu"}, {CONSTANT}, {CONSTANT}, {TRANSDATA}, {TRANSDATA}, {CONSTANT}}),
                "success");
    }
    if (node->GetType() == "Relu") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Add"}}), "success");
      EXPECT_EQ(checker.StrictConnectTo(0, {{"DynamicRNNV3"}}), "success");
    }
    if (node->GetType() == "Add") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{DATA}, {CONSTANT}}), "success");
      EXPECT_EQ(checker.StrictConnectTo(0, {{"Relu"}}), "success");
      auto new_const = node->GetInDataNodes().at(1);
      EXPECT_STREQ(new_const->GetType().c_str(), CONSTANT);

      // check value
      ConstGeTensorPtr weight;
      EXPECT_TRUE(ConstantUtils::GetWeight(new_const->GetOpDesc(), 0, weight));
      int64_t *out_data = (int64_t *)weight->GetData().data();
      vector<int64_t> shape_in_const;
      for (size_t i = 0; i < x_reshape_const_data.size(); ++i) {
        shape_in_const.emplace_back(out_data[i]);
      }
      EXPECT_EQ(shape_in_const, x_reshape_const_data);
    }
  }
}

/**
 * pattern graph:    target graph:          replace graph:
 *
 *    data                data                 data
 *     |                   |                   /   \
 *    abs1                abs1              relu   abs
 *   /   \               /  \                |     |
 *  exp  relu          exp   relu            netoutput
 *                       \   /
 *                       add
 *                        |
 *                     netoutput
 *
 *
 */
TEST_F(UtestMatchReplacer, InputMultiConsumer_1Input_2Output_Replace) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build boundary
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // replace
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "before_replace_abs");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "after_replace_abs");

  // check replace result
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() == "data1") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectTo(0, {{"Relu"}, {"Abs"}}), "success");
    }
    if (node->GetType() == "Add") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Relu"}, {"Abs"}}), "success");
    }
  }
}

/**
 * pattern graph:    target graph:          replace graph:
 *
 *    data                   data                      data
 *     |                   /     \                     /   \
 *    abs1                abs1   cast               relu   abs
 *   /   \               /  \      |                 |      |
 *  exp  relu          exp   relu  |                netoutput
 *                       \   /     |
 *                       add      |
 *                        |     /
 *                     netoutput
 *
 *
 */
TEST_F(UtestMatchReplacer, ProducerHasConsumerOutOfBoundary) {
  // build target graph
  auto target_graph_builder = es::EsGraphBuilder("target");
  auto target_esb_graph = target_graph_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(target_esb_graph, 0);
  auto abs = EsAbs(data);
  auto exp = EsExp(abs, 0, 0, 0);
  auto relu = EsRelu(abs);
  auto add = EsAdd(exp, relu);
  auto cast = EsCast(data, DT_INT64);
  target_esb_graph->SetGraphOutput(add, 0);
  target_esb_graph->SetGraphOutput(cast, 1);
  auto target_graph = target_graph_builder.BuildAndReset();
  auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);

  // build boundary
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "Abs_0") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // replace
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "before_replace_abs");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "after_replace_abs");

  // check replace result
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() == "data1") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectTo(0, {{"Relu"}, {"Abs"}, {"Cast"}}), "success");
    }
    if (node->GetType() == "Add") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Relu"}, {"Abs"}}), "success");
    }
  }
}

/**
 * pattern graph:    target graph:          replace graph:            expect:
 *
 *    data                   data                      data                     data
 *     |                   /     \                     /   \                  /  \   \
 *    abs1                abs1   cast                 |   abs                |   abs  cast
 *   /   \               /  \      |                   \  /                   \   /    \
 *  exp  relu          exp   relu  |                  netoutput                add     |
 *                       \   /     |                                            \     /
 *                       add      |                                             netoutput
 *                        |     /
 *                     netoutput
 *
 *
 */
TEST_F(UtestMatchReplacer, ReplaceDataConnectToNetoutput) {
  // build target graph
  auto target_graph_builder = es::EsGraphBuilder("target");
  auto target_esb_graph = target_graph_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(target_esb_graph, 0);
  auto abs = EsAbs(data);
  auto exp = EsExp(abs, 0, 0, 0);
  auto relu = EsRelu(abs);
  auto add = EsAdd(exp, relu);
  auto cast = EsCast(data, DT_INT64);
  target_esb_graph->SetGraphOutput(add, 0);
  target_esb_graph->SetGraphOutput(cast, 1);
  auto target_graph = target_graph_builder.BuildAndReset();
  auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);

  // build boundary
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "Abs_0") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(data_replace, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // replace
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "before_replace_abs");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "after_replace_abs");

  // check replace result
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() == "data1") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectTo(0, {{"Relu"}, {"Abs"}, {"Cast"}}), "success");
    }
    if (node->GetType() == "Add") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Data"}, {"Abs"}}), "success");
    }
  }
}

/**
 * N to 0
 * pattern graph:    target graph:          replace graph:
 *
 *    data                data                 data
 *     |                   |                   /   \
 *    abs1                abs1               netoutput
 *   /   \               /  \
 *  exp  relu          exp   relu
 *                       \   /
 *                       add
 *                        |
 *                     netoutput
 */
TEST_F(UtestMatchReplacer, delete_nodes_in_boundary) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build boundary
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  replace_esb_graph->SetGraphOutput(data_replace, 0);
  replace_esb_graph->SetGraphOutput(data_replace, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  GraphUtils::DumpGEGraphToOnnx(*GraphUtilsEx::GetComputeGraph(*replace_graph), "replace");
  // replace
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "before_replace_abs");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "after_replace_abs");

  // check replace result
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "Add") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Data"}, {"Data"}}), "success");
    }
  }
}
namespace {
constexpr char kCalcOpType[] = "Relu";
// 让 IsolateNode 的 NoOp 优化分支命中所需的最小扇入扇出：40 * 30 = 1200 > kNoOpOptimizeThreshold(1000)
constexpr uint32_t kNoOpFanIn = 40U;
constexpr uint32_t kNoOpFanOut = 30U;

using GraphFactory = std::function<ComputeGraphPtr()>;

// 只含数据边/控制边的最小计算图构造器：不做拓扑排序，节点表顺序即插入顺序，
// 便于把「批量剪除」与「逐节点剪除」的最终图做逐行指纹比对
class PruneGraphBuilder {
 public:
  explicit PruneGraphBuilder(const std::string &name) : graph_(std::make_shared<ComputeGraph>(name)) {}

  NodePtr AddNode(const std::string &name, uint32_t in_num, uint32_t out_num) {
    auto tensor_desc = std::make_shared<GeTensorDesc>();
    tensor_desc->SetShape(GeShape(std::vector<int64_t>{1, 4}));
    tensor_desc->SetFormat(FORMAT_ND);
    tensor_desc->SetDataType(DT_FLOAT);
    auto op_desc = std::make_shared<OpDesc>(name, kCalcOpType);
    for (uint32_t i = 0U; i < in_num; ++i) {
      op_desc->AddInputDesc(tensor_desc->Clone());
    }
    for (uint32_t i = 0U; i < out_num; ++i) {
      op_desc->AddOutputDesc(tensor_desc->Clone());
    }
    op_desc->AddInferFunc([](Operator &) { return GRAPH_SUCCESS; });
    return graph_->AddNode(op_desc);
  }

  void AddDataEdge(const NodePtr &src_node, uint32_t src_idx, const NodePtr &dst_node, uint32_t dst_idx) {
    EXPECT_EQ(GraphUtils::AddEdge(src_node->GetOutDataAnchor(static_cast<int32_t>(src_idx)),
                                  dst_node->GetInDataAnchor(static_cast<int32_t>(dst_idx))),
              GRAPH_SUCCESS);
  }

  void AddCtrlEdge(const NodePtr &src_node, const NodePtr &dst_node) {
    EXPECT_EQ(GraphUtils::AddEdge(src_node->GetOutControlAnchor(), dst_node->GetInControlAnchor()), GRAPH_SUCCESS);
  }

  const ComputeGraphPtr &GetGraph() const {
    return graph_;
  }

 private:
  ComputeGraphPtr graph_;
};

template <typename NodeContainer>
std::vector<std::string> GetNodeNames(const NodeContainer &nodes) {
  std::vector<std::string> names;
  for (const auto &node : nodes) {
    names.emplace_back(node->GetName());
  }
  return names;
}

std::vector<NodePtr> FindNodesByName(const ComputeGraphPtr &graph, const std::vector<std::string> &names) {
  std::vector<NodePtr> nodes;
  for (const auto &name : names) {
    const auto node = graph->FindNode(name);
    EXPECT_NE(node, nullptr);
    if (node != nullptr) {
      nodes.emplace_back(node);
    }
  }
  return nodes;
}

// 基线实现：多轮全量扫描 + 逐节点「隔离 / 从图中删除 / 清 owner graph」，返回实际删除顺序
std::vector<std::string> RunBaselinePrune(const ComputeGraphPtr &graph, const std::vector<NodePtr> &subgraph_nodes) {
  std::vector<std::string> remove_order;
  std::unordered_set<NodePtr> removed_nodes;
  bool removed_in_last_round = true;
  while (removed_in_last_round) {
    removed_in_last_round = false;
    for (const auto &node : subgraph_nodes) {
      if ((node->GetOutDataNodesSize() != 0U) || (!removed_nodes.insert(node).second)) {
        continue;
      }
      EXPECT_EQ(GraphUtils::IsolateNode(node, {}), GRAPH_SUCCESS);
      EXPECT_EQ(GraphUtils::RemoveNodeWithoutRelink(graph, node), GRAPH_SUCCESS);
      EXPECT_EQ(node->ClearOwnerGraph(nullptr), GRAPH_SUCCESS);
      remove_order.emplace_back(node->GetName());
      removed_in_last_round = true;
    }
  }
  return remove_order;
}

// 图指纹：节点表顺序 + 每个节点的 id + 全部数据边（含锚点序号，可体现重复边）+ 全部控制边
std::vector<std::string> DumpGraphFingerprint(const ComputeGraphPtr &graph) {
  std::vector<std::string> fingerprint;
  std::vector<InDataAnchor *> peer_in_anchors;
  for (const auto &node : graph->GetDirectNode()) {
    fingerprint.emplace_back("node " + node->GetName() + " id " + std::to_string(node->GetOpDesc()->GetId()));
    for (const auto &out_anchor : node->GetAllOutDataAnchorsPtr()) {
      if (out_anchor == nullptr) {
        continue;
      }
      peer_in_anchors.clear();
      out_anchor->GetPeerInDataAnchorsPtr(peer_in_anchors);
      for (const auto *peer_in_anchor : peer_in_anchors) {
        fingerprint.emplace_back("data " + node->GetName() + ":" + std::to_string(out_anchor->GetIdx()) + " -> " +
                                 peer_in_anchor->GetOwnerNodeBarePtr()->GetName() + ":" +
                                 std::to_string(peer_in_anchor->GetIdx()));
      }
    }
    // 控制边的挂载顺序来自 IsolateNode 内部按 NodePtr 地址排序的 std::set，
    // 与两张图各自的堆地址有关，因此这里排序后再比对；数据边顺序是确定的，保持原序
    std::vector<std::string> ctrl_lines;
    for (const auto &out_ctrl_node : node->GetOutControlNodes()) {
      ctrl_lines.emplace_back("ctrl " + node->GetName() + " -> " + out_ctrl_node->GetName());
    }
    std::sort(ctrl_lines.begin(), ctrl_lines.end());
    fingerprint.insert(fingerprint.end(), ctrl_lines.begin(), ctrl_lines.end());
  }
  return fingerprint;
}

// 双实现对照：离线复算出的删除顺序与基线循环的实际删除顺序逐项相等（不只比集合），
// 且离线复算过程对图零副作用。build_graph 每次调用产出一张结构相同的新图，两条实现互不干扰
void ExpectPruneOrderEqualsBaseline(const GraphFactory &build_graph, const std::vector<std::string> &subgraph_names,
                                    const std::vector<std::string> &expect_order) {
  const auto calc_graph = build_graph();
  ASSERT_NE(calc_graph, nullptr);
  const auto calc_nodes = FindNodesByName(calc_graph, subgraph_names);
  ASSERT_EQ(calc_nodes.size(), subgraph_names.size());
  std::vector<uint32_t> out_sizes_before_calc;
  for (const auto &node : calc_nodes) {
    out_sizes_before_calc.emplace_back(node->GetOutDataNodesSize());
  }
  const auto node_num_before_calc = calc_graph->GetDirectNodesSize();

  const auto prune_order_names = GetNodeNames(CalcFusedNodePruneOrder(calc_nodes));
  EXPECT_EQ(prune_order_names, expect_order);

  EXPECT_EQ(calc_graph->GetDirectNodesSize(), node_num_before_calc);
  for (size_t i = 0U; i < calc_nodes.size(); ++i) {
    EXPECT_EQ(calc_nodes[i]->GetOwnerComputeGraph(), calc_graph);
    EXPECT_EQ(calc_nodes[i]->GetOutDataNodesSize(), out_sizes_before_calc[i]);
  }

  const auto baseline_graph = build_graph();
  ASSERT_NE(baseline_graph, nullptr);
  const auto baseline_nodes = FindNodesByName(baseline_graph, subgraph_names);
  ASSERT_EQ(baseline_nodes.size(), subgraph_names.size());
  EXPECT_EQ(prune_order_names, RunBaselinePrune(baseline_graph, baseline_nodes));
}

// 批量入口与「逐节点 IsolateNode + RemoveNodeWithoutRelink + ClearOwnerGraph」产出完全相同的图：
// 节点表顺序、各节点 id、全部数据边与控制边、子图数量逐项一致
void ExpectBatchRemoveEqualsBaseline(const GraphFactory &build_graph, const std::vector<std::string> &subgraph_names) {
  const auto order_graph = build_graph();
  ASSERT_NE(order_graph, nullptr);
  const auto prune_order_names = GetNodeNames(CalcFusedNodePruneOrder(FindNodesByName(order_graph, subgraph_names)));
  ASSERT_FALSE(prune_order_names.empty());

  const auto baseline_graph = build_graph();
  ASSERT_NE(baseline_graph, nullptr);
  for (const auto &name : prune_order_names) {
    const auto node = baseline_graph->FindNode(name);
    ASSERT_NE(node, nullptr);
    ASSERT_EQ(GraphUtils::IsolateNode(node, {}), GRAPH_SUCCESS);
    ASSERT_EQ(GraphUtils::RemoveNodeWithoutRelink(baseline_graph, node), GRAPH_SUCCESS);
    ASSERT_EQ(node->ClearOwnerGraph(nullptr), GRAPH_SUCCESS);
  }

  const auto batch_graph = build_graph();
  ASSERT_NE(batch_graph, nullptr);
  std::vector<std::string> callback_names;
  ASSERT_EQ(GraphUtils::IsolateAndRemoveNodesWithoutRelink(batch_graph, FindNodesByName(batch_graph, prune_order_names),
                                                           [&callback_names](const NodePtr &node) {
                                                             callback_names.emplace_back(node->GetName());
                                                             return GRAPH_SUCCESS;
                                                           }),
            GRAPH_SUCCESS);
  EXPECT_EQ(callback_names, prune_order_names);
  EXPECT_EQ(batch_graph->GetDirectNodesSize(), baseline_graph->GetDirectNodesSize());
  EXPECT_EQ(batch_graph->GetAllSubgraphs().size(), baseline_graph->GetAllSubgraphs().size());
  EXPECT_EQ(DumpGraphFingerprint(batch_graph), DumpGraphFingerprint(baseline_graph));
}

// 链式：n0 -> n1 -> n2
GraphFactory BuildChainGraph() {
  return []() {
    auto builder = PruneGraphBuilder("chain");
    const auto n0 = builder.AddNode("n0", 0U, 1U);
    const auto n1 = builder.AddNode("n1", 1U, 1U);
    const auto n2 = builder.AddNode("n2", 1U, 0U);
    builder.AddDataEdge(n0, 0U, n1, 0U);
    builder.AddDataEdge(n1, 0U, n2, 0U);
    return builder.GetGraph();
  };
}

// 树式：root 的两个出锚点分别接 c1、c2
GraphFactory BuildTreeGraph() {
  return []() {
    auto builder = PruneGraphBuilder("tree");
    const auto root = builder.AddNode("root", 0U, 2U);
    const auto c1 = builder.AddNode("c1", 1U, 0U);
    const auto c2 = builder.AddNode("c2", 1U, 0U);
    builder.AddDataEdge(root, 0U, c1, 0U);
    builder.AddDataEdge(root, 1U, c2, 0U);
    return builder.GetGraph();
  };
}

// 菱形：a -> b、a -> c、b -> d、c -> d
GraphFactory BuildDiamondGraph() {
  return []() {
    auto builder = PruneGraphBuilder("diamond");
    const auto a = builder.AddNode("a", 0U, 2U);
    const auto b = builder.AddNode("b", 1U, 1U);
    const auto c = builder.AddNode("c", 1U, 1U);
    const auto d = builder.AddNode("d", 2U, 0U);
    builder.AddDataEdge(a, 0U, b, 0U);
    builder.AddDataEdge(a, 1U, c, 0U);
    builder.AddDataEdge(b, 0U, d, 0U);
    builder.AddDataEdge(c, 0U, d, 1U);
    return builder.GetGraph();
  };
}

// 重复边：a 的两个不同出锚点都指向 b，构成两条边实例
GraphFactory BuildDuplicateEdgeGraph() {
  return []() {
    auto builder = PruneGraphBuilder("duplicate_edge");
    const auto a = builder.AddNode("a", 0U, 2U);
    const auto b = builder.AddNode("b", 2U, 0U);
    builder.AddDataEdge(a, 0U, b, 0U);
    builder.AddDataEdge(a, 1U, b, 1U);
    return builder.GetGraph();
  };
}

// 自环：s 的 out0 指回自己的 in0，out1 指向 t。s 的出数据边数永不归零，因此永远不会被剪除
GraphFactory BuildSelfLoopGraph() {
  return []() {
    auto builder = PruneGraphBuilder("self_loop");
    const auto s = builder.AddNode("s", 1U, 2U);
    const auto t = builder.AddNode("t", 1U, 0U);
    builder.AddDataEdge(s, 0U, s, 0U);
    builder.AddDataEdge(s, 1U, t, 0U);
    return builder.GetGraph();
  };
}

// 子图外消费者：a -> b -> keep，keep 不在被融合子图内，a/b 都不得被剪除
GraphFactory BuildExternalConsumerGraph() {
  return []() {
    auto builder = PruneGraphBuilder("external_consumer");
    const auto a = builder.AddNode("a", 0U, 1U);
    const auto b = builder.AddNode("b", 1U, 1U);
    const auto keep = builder.AddNode("keep", 1U, 0U);
    builder.AddDataEdge(a, 0U, b, 0U);
    builder.AddDataEdge(b, 0U, keep, 0U);
    return builder.GetGraph();
  };
}

// 含子图节点：p -> call，call 挂一个子图，剪除 call 时子图要一并递归删除
GraphFactory BuildSubgraphNodeGraph() {
  return []() {
    auto builder = PruneGraphBuilder("with_subgraph");
    const auto p = builder.AddNode("p", 0U, 1U);
    const auto call = builder.AddNode("call", 1U, 0U);
    builder.AddDataEdge(p, 0U, call, 0U);
    auto child_builder = PruneGraphBuilder("child");
    child_builder.AddNode("child_node", 0U, 0U);
    const auto child_graph = child_builder.GetGraph();
    EXPECT_EQ(NodeUtils::AddSubgraph(call, "child", child_graph), GRAPH_SUCCESS);
    return builder.GetGraph();
  };
}

// NoOp 命中形态：hub 有 kNoOpFanIn 个数据前驱、kNoOpFanOut 个控制后继，自身出数据边为 0 ⇒ 会被剪除；
// 剪除时 in × out > 1000 触发 IsolateNode 的 NoOp 优化分支，该分支会往图里新增一个 NoOp 节点，
// 其 id 与在节点表中的位置取决于「隔离」与「擦除」的交错顺序
GraphFactory BuildNoOpHubGraph() {
  return []() {
    auto builder = PruneGraphBuilder("noop_hub");
    const auto hub = builder.AddNode("hub", kNoOpFanIn, 0U);
    std::vector<NodePtr> ctrl_succs;
    for (uint32_t i = 0U; i < kNoOpFanOut; ++i) {
      ctrl_succs.emplace_back(builder.AddNode("succ_" + std::to_string(i), 0U, 0U));
    }
    std::vector<NodePtr> data_preds;
    for (uint32_t i = 0U; i < kNoOpFanIn; ++i) {
      const auto pred = builder.AddNode("pred_" + std::to_string(i), 0U, 1U);
      data_preds.emplace_back(pred);
      builder.AddDataEdge(pred, 0U, hub, i);
    }
    for (const auto &succ : ctrl_succs) {
      builder.AddCtrlEdge(hub, succ);
    }
    return builder.GetGraph();
  };
}

std::vector<std::string> BuildNoOpHubSubgraphNames() {
  std::vector<std::string> names{"hub"};
  for (uint32_t i = 0U; i < kNoOpFanIn; ++i) {
    names.emplace_back("pred_" + std::to_string(i));
  }
  return names;
}

}  // namespace

class GraphRewriterUT : public testing::Test {};

// 被融合子图的删除集与删除顺序：离线复算结果必须与基线循环的实际删除序逐项相等
TEST_F(GraphRewriterUT, PruneOrder_EqualsBaselineRemoveSequence) {
  ExpectPruneOrderEqualsBaseline(BuildChainGraph(), {"n0", "n1", "n2"}, {"n2", "n1", "n0"});
  ExpectPruneOrderEqualsBaseline(BuildTreeGraph(), {"root", "c1", "c2"}, {"c1", "c2", "root"});
  ExpectPruneOrderEqualsBaseline(BuildDiamondGraph(), {"a", "b", "c", "d"}, {"d", "b", "c", "a"});
  ExpectPruneOrderEqualsBaseline(BuildDuplicateEdgeGraph(), {"a", "b"}, {"b", "a"});
  ExpectPruneOrderEqualsBaseline(BuildSelfLoopGraph(), {"s", "t"}, {"t"});
  ExpectPruneOrderEqualsBaseline(BuildExternalConsumerGraph(), {"a", "b"}, {});
  ExpectPruneOrderEqualsBaseline(BuildSubgraphNodeGraph(), {"p", "call"}, {"call", "p"});
  ExpectPruneOrderEqualsBaseline(BuildNoOpHubGraph(), BuildNoOpHubSubgraphNames(), BuildNoOpHubSubgraphNames());
}

// 子图节点只取一部分时，指向子图外的那条出数据边会让节点一直不被剪除；
// 反之只要出边都落在子图内，节点就会随着后继被剪除而依次进入删除集
TEST_F(GraphRewriterUT, PruneOrder_PartialSubgraph) {
  // n1 的出边指向子图外的 n2 ⇒ n0/n1 都留着
  ExpectPruneOrderEqualsBaseline(BuildChainGraph(), {"n0", "n1"}, {});
  // n2 无出边先删，n1 的出边随之清空 ⇒ 再删 n1；n0 的出边指向子图外的 n1，不参与
  ExpectPruneOrderEqualsBaseline(BuildChainGraph(), {"n1", "n2"}, {"n2", "n1"});
  ExpectPruneOrderEqualsBaseline(BuildDiamondGraph(), {"b", "d"}, {"d", "b"});
  // a 的出边指向子图外的 b/c ⇒ 只有 d 被剪除
  ExpectPruneOrderEqualsBaseline(BuildDiamondGraph(), {"a", "d"}, {"d"});
}

// 批量删除入口与逐节点删除产出完全相同的图（含 NoOp 分支新增节点的名字、id 与在节点表中的位置）
TEST_F(GraphRewriterUT, BatchRemove_ProducesSameGraphAsBaselineSequence) {
  ExpectBatchRemoveEqualsBaseline(BuildChainGraph(), {"n0", "n1", "n2"});
  ExpectBatchRemoveEqualsBaseline(BuildTreeGraph(), {"root", "c1", "c2"});
  ExpectBatchRemoveEqualsBaseline(BuildDiamondGraph(), {"a", "b", "c", "d"});
  ExpectBatchRemoveEqualsBaseline(BuildDuplicateEdgeGraph(), {"a", "b"});
  ExpectBatchRemoveEqualsBaseline(BuildSelfLoopGraph(), {"s", "t"});
  ExpectBatchRemoveEqualsBaseline(BuildSubgraphNodeGraph(), {"p", "call"});
  ExpectBatchRemoveEqualsBaseline(BuildNoOpHubGraph(), BuildNoOpHubSubgraphNames());
}

// 待删节点后面还有非待删节点：预定位遍历到最靠后的待删节点即停，其后的节点表与边完全不动，
// 结果与逐节点删除相同。节点表顺序 tail, s1, s2, head 与拓扑序无关，s1 -> s2 构成可剪除的链
TEST_F(GraphRewriterUT, BatchRemove_StopsAtLastTargetWithTrailingNodes) {
  const auto build_graph = [] {
    PruneGraphBuilder builder("prune_trailing");
    builder.AddNode("tail", 0U, 0U);
    const auto s1 = builder.AddNode("s1", 0U, 1U);
    const auto s2 = builder.AddNode("s2", 1U, 0U);
    builder.AddNode("head", 0U, 0U);
    builder.AddDataEdge(s1, 0U, s2, 0U);
    return builder.GetGraph();
  };
  ExpectBatchRemoveEqualsBaseline(build_graph, {"s1", "s2"});
  ExpectBatchRemoveEqualsBaseline(build_graph, {"s2"});
}

// 失败契约与单节点入口一致
TEST_F(GraphRewriterUT, BatchRemove_KeepsBaselineFailureContract) {
  const auto build_graph = BuildChainGraph();

  const auto empty_graph = build_graph();
  ASSERT_NE(empty_graph, nullptr);
  EXPECT_EQ(GraphUtils::IsolateAndRemoveNodesWithoutRelink(empty_graph, std::vector<NodePtr>{}), GRAPH_SUCCESS);
  EXPECT_EQ(empty_graph->GetDirectNodesSize(), 3U);

  // 含空指针：空指针之前的节点照常处理完，遇到空指针即失败——与基线循环逐节点调用时一致
  const auto null_graph = build_graph();
  ASSERT_NE(null_graph, nullptr);
  std::vector<NodePtr> nodes_with_null{null_graph->FindNode("n2"), nullptr};
  EXPECT_EQ(GraphUtils::IsolateAndRemoveNodesWithoutRelink(null_graph, nodes_with_null), GRAPH_FAILED);
  EXPECT_EQ(null_graph->GetDirectNodesSize(), 2U);

  const auto null_baseline_graph = build_graph();
  ASSERT_NE(null_baseline_graph, nullptr);
  const auto baseline_n2 = null_baseline_graph->FindNode("n2");
  ASSERT_NE(baseline_n2, nullptr);
  EXPECT_EQ(GraphUtils::IsolateNode(baseline_n2, {}), GRAPH_SUCCESS);
  EXPECT_EQ(GraphUtils::RemoveNodeWithoutRelink(null_baseline_graph, baseline_n2), GRAPH_SUCCESS);
  EXPECT_EQ(GraphUtils::RemoveNodeWithoutRelink(null_baseline_graph, nullptr), GRAPH_FAILED);
  EXPECT_EQ(null_baseline_graph->GetDirectNodesSize(), null_graph->GetDirectNodesSize());
  EXPECT_EQ(DumpGraphFingerprint(null_baseline_graph), DumpGraphFingerprint(null_graph));

  const auto graph = build_graph();
  const auto other_graph = build_graph();
  ASSERT_NE(graph, nullptr);
  ASSERT_NE(other_graph, nullptr);
  const auto foreign_node = other_graph->FindNode("n2");
  ASSERT_NE(foreign_node, nullptr);
  EXPECT_EQ(GraphUtils::IsolateAndRemoveNodesWithoutRelink(graph, {foreign_node}), GRAPH_FAILED);
  EXPECT_EQ(graph->GetDirectNodesSize(), 3U);

  const auto foreign_baseline_graph = build_graph();
  ASSERT_NE(foreign_baseline_graph, nullptr);
  EXPECT_EQ(GraphUtils::RemoveNodeWithoutRelink(foreign_baseline_graph, foreign_node), GRAPH_FAILED);
}

// 回调返回失败时立即中断，后续节点不再处理
TEST_F(GraphRewriterUT, BatchRemove_CallbackFailureStopsRemainingNodes) {
  const auto graph = BuildChainGraph()();
  ASSERT_NE(graph, nullptr);
  size_t callback_count = 0U;
  const auto ret = GraphUtils::IsolateAndRemoveNodesWithoutRelink(
      graph, FindNodesByName(graph, {"n2", "n1", "n0"}), [&callback_count](const NodePtr &) {
        ++callback_count;
        return (callback_count == 1U) ? GRAPH_FAILED : GRAPH_SUCCESS;
      });
  EXPECT_EQ(ret, GRAPH_FAILED);
  EXPECT_EQ(callback_count, 1U);
  EXPECT_EQ(graph->GetDirectNodesSize(), 2U);
}

// old_nodes 内部的控制边不搬到 noop 上，跨边界的控制前驱/后继才搬；old_nodes 含重复项时结论不变
TEST_F(GraphRewriterUT, CtrlEdgesInsideOldNodesAreFiltered) {
  auto builder = PruneGraphBuilder("inherit_ctrl");
  const auto e1 = builder.AddNode("e1", 0U, 0U);
  const auto old1 = builder.AddNode("old1", 0U, 0U);
  const auto old2 = builder.AddNode("old2", 0U, 0U);
  const auto e2 = builder.AddNode("e2", 0U, 0U);
  const auto new1 = builder.AddNode("new1", 0U, 0U);
  builder.AddCtrlEdge(e1, old1);
  builder.AddCtrlEdge(old1, old2);
  builder.AddCtrlEdge(old2, e2);
  const auto graph = builder.GetGraph();

  EXPECT_EQ(GraphUtils::InheritExecutionOrder({new1}, {old1, old2, old1}, graph), GRAPH_SUCCESS);

  const auto noop_in = graph->FindNode("noop_in_new1");
  ASSERT_NE(noop_in, nullptr);
  EXPECT_EQ(GetNodeNames(noop_in->GetInControlNodes()), (std::vector<std::string>{"e1"}));
  const auto noop_out = graph->FindNode("noop_out_new1");
  ASSERT_NE(noop_out, nullptr);
  EXPECT_EQ(GetNodeNames(noop_out->GetOutControlNodes()), (std::vector<std::string>{"e2"}));
  EXPECT_EQ(GetNodeNames(new1->GetInControlNodes()), (std::vector<std::string>{"noop_in_new1"}));
  EXPECT_EQ(GetNodeNames(new1->GetOutControlNodes()), (std::vector<std::string>{"noop_out_new1"}));
}

// 控制邻居全部落在 old_nodes 内时，两个 noop 都被建了又删，new_nodes 上不挂任何控制边
TEST_F(GraphRewriterUT, NoCrossBoundaryCtrlEdgeRemovesBothNoOps) {
  auto builder = PruneGraphBuilder("inherit_ctrl_inner_only");
  const auto old1 = builder.AddNode("old1", 0U, 0U);
  const auto old2 = builder.AddNode("old2", 0U, 0U);
  const auto new1 = builder.AddNode("new1", 0U, 0U);
  builder.AddCtrlEdge(old1, old2);
  const auto graph = builder.GetGraph();

  EXPECT_EQ(GraphUtils::InheritExecutionOrder({new1}, {old1, old2}, graph), GRAPH_SUCCESS);
  EXPECT_EQ(graph->FindNode("noop_in_new1"), nullptr);
  EXPECT_EQ(graph->FindNode("noop_out_new1"), nullptr);
  EXPECT_EQ(new1->GetInControlNodesSize(), 0U);
  EXPECT_EQ(new1->GetOutControlNodesSize(), 0U);
}

// 只有入侧跨边界控制边：走基线路径——noop_in 保留，noop_out 建后即删；被保留的 noop_in 取号
// 等于进入时的节点数，之后的取号与「noop_out 建过又删掉」的基线一致
TEST_F(GraphRewriterUT, OnlyInSideCtrlEdgeKeepsNoOpIn) {
  auto builder = PruneGraphBuilder("inherit_ctrl_in_only");
  const auto e1 = builder.AddNode("e1", 0U, 0U);
  const auto old1 = builder.AddNode("old1", 0U, 0U);
  const auto old2 = builder.AddNode("old2", 0U, 0U);
  const auto new1 = builder.AddNode("new1", 0U, 0U);
  builder.AddCtrlEdge(e1, old1);
  const auto graph = builder.GetGraph();
  const int64_t size_before = static_cast<int64_t>(graph->GetDirectNode().size());

  EXPECT_EQ(GraphUtils::InheritExecutionOrder({new1}, {old1, old2}, graph), GRAPH_SUCCESS);

  const auto noop_in = graph->FindNode("noop_in_new1");
  ASSERT_NE(noop_in, nullptr);
  EXPECT_EQ(noop_in->GetOpDesc()->GetId(), size_before);
  EXPECT_EQ(GetNodeNames(noop_in->GetInControlNodes()), (std::vector<std::string>{"e1"}));
  EXPECT_EQ(graph->FindNode("noop_out_new1"), nullptr);
  EXPECT_EQ(GetNodeNames(new1->GetInControlNodes()), (std::vector<std::string>{"noop_in_new1"}));
  EXPECT_EQ(new1->GetOutControlNodesSize(), 0U);
  const auto later = graph->AddNode(OpDescBuilder("later", NOOP).Build());
  ASSERT_NE(later, nullptr);
  EXPECT_EQ(later->GetOpDesc()->GetId(), size_before + 1);
}

// 只有出侧跨边界控制边：基线先建 noop_in（取号 size_before）再建 noop_out（取号 size_before + 1），
// 然后删掉 noop_in。全有或全无的探测必须保留这个顺序，被保留的 noop_out 不能取到 size_before
TEST_F(GraphRewriterUT, OnlyOutSideCtrlEdgeKeepsBaselineNoOpOutId) {
  auto builder = PruneGraphBuilder("inherit_ctrl_out_only");
  const auto old1 = builder.AddNode("old1", 0U, 0U);
  const auto old2 = builder.AddNode("old2", 0U, 0U);
  const auto e2 = builder.AddNode("e2", 0U, 0U);
  const auto new1 = builder.AddNode("new1", 0U, 0U);
  builder.AddCtrlEdge(old2, e2);
  const auto graph = builder.GetGraph();
  const int64_t size_before = static_cast<int64_t>(graph->GetDirectNode().size());

  EXPECT_EQ(GraphUtils::InheritExecutionOrder({new1}, {old1, old2}, graph), GRAPH_SUCCESS);

  EXPECT_EQ(graph->FindNode("noop_in_new1"), nullptr);
  const auto noop_out = graph->FindNode("noop_out_new1");
  ASSERT_NE(noop_out, nullptr);
  EXPECT_EQ(noop_out->GetOpDesc()->GetId(), size_before + 1);
  EXPECT_EQ(GetNodeNames(noop_out->GetOutControlNodes()), (std::vector<std::string>{"e2"}));
  EXPECT_EQ(GetNodeNames(new1->GetOutControlNodes()), (std::vector<std::string>{"noop_out_new1"}));
  EXPECT_EQ(new1->GetInControlNodesSize(), 0U);
  const auto later = graph->AddNode(OpDescBuilder("later", NOOP).Build());
  ASSERT_NE(later, nullptr);
  EXPECT_EQ(later->GetOpDesc()->GetId(), size_before + 1);
}

// 两侧都没有跨边界控制边：两个 NoOp 都不建。基线是「建两个 → 都删掉」，计数回到 size_before，
// 因此之后的取号必须与不建完全一致
TEST_F(GraphRewriterUT, NoCrossBoundaryCtrlEdgeKeepsNextNodeId) {
  auto builder = PruneGraphBuilder("inherit_ctrl_no_cross_id");
  const auto old1 = builder.AddNode("old1", 0U, 0U);
  const auto old2 = builder.AddNode("old2", 0U, 0U);
  const auto new1 = builder.AddNode("new1", 0U, 0U);
  builder.AddCtrlEdge(old1, old2);
  const auto graph = builder.GetGraph();
  const int64_t size_before = static_cast<int64_t>(graph->GetDirectNode().size());

  EXPECT_EQ(GraphUtils::InheritExecutionOrder({new1}, {old1, old2}, graph), GRAPH_SUCCESS);
  EXPECT_EQ(static_cast<int64_t>(graph->GetDirectNode().size()), size_before);
  EXPECT_EQ(graph->FindNode("noop_in_new1"), nullptr);
  EXPECT_EQ(graph->FindNode("noop_out_new1"), nullptr);

  const auto later = graph->AddNode(OpDescBuilder("later", NOOP).Build());
  ASSERT_NE(later, nullptr);
  EXPECT_EQ(later->GetOpDesc()->GetId(), size_before);
}

// need_convert_data_edges_2_ctrl_edges 为 true 时，跨边界的数据邻居转成 noop 的控制边，
// old_nodes 内的数据邻居同样被过滤掉
TEST_F(GraphRewriterUT, ConvertDataEdgesUsesSameFilter) {
  auto builder = PruneGraphBuilder("inherit_convert_data");
  const auto e1 = builder.AddNode("e1", 0U, 1U);
  const auto old0 = builder.AddNode("old0", 0U, 1U);
  const auto old1 = builder.AddNode("old1", 2U, 1U);
  const auto e2 = builder.AddNode("e2", 1U, 0U);
  const auto new1 = builder.AddNode("new1", 0U, 0U);
  builder.AddDataEdge(e1, 0U, old1, 0U);
  builder.AddDataEdge(old0, 0U, old1, 1U);
  builder.AddDataEdge(old1, 0U, e2, 0U);
  const auto graph = builder.GetGraph();

  EXPECT_EQ(GraphUtils::InheritExecutionOrder({new1}, {old0, old1}, graph, true), GRAPH_SUCCESS);

  const auto noop_in = graph->FindNode("noop_in_new1");
  ASSERT_NE(noop_in, nullptr);
  EXPECT_EQ(GetNodeNames(noop_in->GetInControlNodes()), (std::vector<std::string>{"e1"}));
  const auto noop_out = graph->FindNode("noop_out_new1");
  ASSERT_NE(noop_out, nullptr);
  EXPECT_EQ(GetNodeNames(noop_out->GetOutControlNodes()), (std::vector<std::string>{"e2"}));
  // 数据边本身不受影响
  EXPECT_EQ(GetNodeNames(old1->GetInDataNodes()), (std::vector<std::string>{"e1", "old0"}));
  EXPECT_EQ(GetNodeNames(old1->GetOutDataNodes()), (std::vector<std::string>{"e2"}));
}

// old_nodes 含 nullptr：不能在探测循环里解引用，也不能把基线的失败变成成功——跳过探测走基线路径，
// 基线先建出两个 NoOp，再由 CopyInCtrlEdges(nullptr, …) 返回 GRAPH_PARAM_INVALID 使整体失败
TEST_F(GraphRewriterUT, NullptrInOldNodesFailsLikeBaseline) {
  auto builder = PruneGraphBuilder("inherit_ctrl_nullptr");
  const auto old1 = builder.AddNode("old1", 0U, 0U);
  const auto new1 = builder.AddNode("new1", 0U, 0U);
  const auto graph = builder.GetGraph();

  EXPECT_NE(GraphUtils::InheritExecutionOrder({new1}, {old1, nullptr}, graph), GRAPH_SUCCESS);
  EXPECT_NE(graph->FindNode("noop_in_new1"), nullptr);
  EXPECT_NE(graph->FindNode("noop_out_new1"), nullptr);
  EXPECT_EQ(new1->GetInControlNodesSize(), 0U);
  EXPECT_EQ(new1->GetOutControlNodesSize(), 0U);
}

// R1（内部 ownership-transfer 入口）：右值入口把替换图节点直接移入目标图（免拷贝，appended 即源节点），
// 左值入口仍移入拷贝节点且用户图保持原样；两条路径得到的目标图结构一致。
// 公有 SubgraphRewriter::Replace(Graph&&) 保持深拷贝语义，见下方 RvalueReplaceKeepsReplacementReusable。
TEST_F(UtestMatchReplacer, RvalueReplaceMovesSourceNodes_LvalueReplaceCopies) {
  const auto lvalue_case = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto lvalue_boundary = BuildAbs1Boundary(lvalue_case);
  auto lvalue_graph = BuildReluAbsReplaceGraph();
  const auto lvalue_replacement = GraphUtilsEx::GetComputeGraph(*lvalue_graph);
  const auto lvalue_source_nodes = lvalue_replacement->GetDirectNode();
  std::vector<NodePtr> lvalue_appended;
  EXPECT_EQ(ReplaceSubgraphAndReport(lvalue_boundary, *lvalue_graph, lvalue_appended), SUCCESS);
  EXPECT_EQ(lvalue_appended.size(), 2U);
  for (const auto &node : lvalue_appended) {
    EXPECT_EQ(node->GetOwnerComputeGraph(), lvalue_case);
    EXPECT_EQ(std::find(lvalue_source_nodes.begin(), lvalue_source_nodes.end(), node), lvalue_source_nodes.end());
  }
  for (const auto &node : lvalue_source_nodes) {
    EXPECT_EQ(node->GetOwnerComputeGraph(), lvalue_replacement);
  }

  const auto rvalue_case = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto rvalue_boundary = BuildAbs1Boundary(rvalue_case);
  auto rvalue_graph = BuildReluAbsReplaceGraph();
  const auto rvalue_replacement = GraphUtilsEx::GetComputeGraph(*rvalue_graph);
  const auto rvalue_source_nodes = rvalue_replacement->GetDirectNode();
  std::vector<NodePtr> rvalue_appended;
  EXPECT_EQ(ReplaceSubgraphAndReport(rvalue_boundary, std::move(*rvalue_graph), rvalue_appended), SUCCESS);
  EXPECT_EQ(rvalue_appended.size(), 2U);
  for (const auto &node : rvalue_appended) {
    EXPECT_NE(std::find(rvalue_source_nodes.begin(), rvalue_source_nodes.end(), node), rvalue_source_nodes.end());
    EXPECT_EQ(node->GetOwnerComputeGraph(), rvalue_case);
  }
  EXPECT_EQ(GetNodeTypeOutDegreeSignature(rvalue_case), GetNodeTypeOutDegreeSignature(lvalue_case));
}

// 公有右值 Replace 保持深拷贝语义：同一张替换图可以先后用于两个目标图，且替换图节点不会被移走。
TEST_F(UtestMatchReplacer, RvalueReplaceKeepsReplacementReusable) {
  const auto target_a = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto boundary_a = BuildAbs1Boundary(target_a);
  const auto target_b = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto boundary_b = BuildAbs1Boundary(target_b);
  auto replace_graph = BuildReluAbsReplaceGraph();
  const auto replacement_compute_graph = GraphUtilsEx::GetComputeGraph(*replace_graph);
  ASSERT_NE(replacement_compute_graph, nullptr);

  EXPECT_EQ(SubgraphRewriter::Replace(boundary_a, std::move(*replace_graph)), SUCCESS);
  // 深拷贝后替换图节点仍属于替换图，未被移入目标图
  for (const auto &node : replacement_compute_graph->GetDirectNode()) {
    EXPECT_EQ(node->GetOwnerComputeGraph(), replacement_compute_graph);
  }
  // 同一张替换图可以再次用于另一个目标图
  EXPECT_EQ(SubgraphRewriter::Replace(boundary_b, std::move(*replace_graph)), SUCCESS);
}

// 带 CustomPassContext 的右值重载同样保持深拷贝语义，同一张替换图可以复用。
TEST_F(UtestMatchReplacer, RvalueReplaceWithCtxKeepsReplacementReusable) {
  const auto target_a = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto boundary_a = BuildAbs1Boundary(target_a);
  const auto target_b = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto boundary_b = BuildAbs1Boundary(target_b);
  auto replace_graph = BuildReluAbsReplaceGraph();
  CustomPassContext ctx_a;
  ctx_a.SetPassName("rewrite_ctx_reuse_a");
  CustomPassContext ctx_b;
  ctx_b.SetPassName("rewrite_ctx_reuse_b");

  EXPECT_EQ(SubgraphRewriter::Replace(boundary_a, std::move(*replace_graph), ctx_a), SUCCESS);
  EXPECT_EQ(SubgraphRewriter::Replace(boundary_b, std::move(*replace_graph), ctx_b), SUCCESS);
}

// 免拷贝替换图移入目标图后，数据锚点与控制锚点混连的跨图边也必须清理：
// OutDataAnchor -> InControlAnchor 与 OutControlAnchor -> InDataAnchor 两个方向都要覆盖。
TEST_F(UtestMatchReplacer, Replace_UnlinksMixedDataControlEdges_RvalueGraph) {
  const auto target = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto boundary = BuildAbs1Boundary(target);
  auto replace_graph = BuildReluAbsReplaceGraph();
  const auto replacement = GraphUtilsEx::GetComputeGraph(*replace_graph);
  ASSERT_NE(replacement, nullptr);

  NodePtr replacement_netoutput;
  NodePtr replacement_relu;
  for (const auto &node : replacement->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), NETOUTPUT) == 0) {
      replacement_netoutput = node;
    } else if (strcmp(node->GetTypePtr(), "Relu") == 0) {
      replacement_relu = node;
    }
  }
  ASSERT_NE(replacement_netoutput, nullptr);
  ASSERT_NE(replacement_relu, nullptr);

  // 数据输出 -> 控制输入。控制输出 -> 数据输入会占用 InDataAnchor 的唯一 peer，
  // 与替换图的数据输入重连冲突，不作为有效替换图构造。
  ASSERT_EQ(GraphUtils::AddEdge(replacement_relu->GetOutDataAnchor(0), replacement_netoutput->GetInControlAnchor()),
            GRAPH_SUCCESS);

  std::vector<NodePtr> appended;
  ASSERT_EQ(ReplaceSubgraphAndReport(boundary, std::move(*replace_graph), appended), SUCCESS);
  ASSERT_EQ(appended.size(), 2U);
  ASSERT_EQ(replacement_relu->GetOwnerComputeGraph(), target);

  for (const auto &peer : replacement_relu->GetOutDataAnchor(0)->GetPeerAnchors()) {
    EXPECT_NE(peer->GetOwnerNode(), replacement_netoutput);
  }
}

// 控制输出 -> 数据输入的反方向混连边也必须清理。
TEST_F(UtestMatchReplacer, Replace_UnlinksControlToDataEdge_RvalueGraph) {
  const auto target = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto boundary = BuildAbs1Boundary(target);
  auto replace_graph = BuildReluAbsReplaceGraph();
  const auto replacement = GraphUtilsEx::GetComputeGraph(*replace_graph);
  ASSERT_NE(replacement, nullptr);

  NodePtr replacement_data;
  NodePtr replacement_abs;
  for (const auto &node : replacement->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), DATA) == 0) {
      replacement_data = node;
    } else if (strcmp(node->GetTypePtr(), "Abs") == 0) {
      replacement_abs = node;
    }
  }
  ASSERT_NE(replacement_data, nullptr);
  ASSERT_NE(replacement_abs, nullptr);

  // 先断开 Data -> Abs 的数据边，再让 Data 的控制输出连接 Abs 的数据输入。
  ASSERT_EQ(GraphUtils::RemoveEdge(replacement_data->GetOutDataAnchor(0), replacement_abs->GetInDataAnchor(0)),
            GRAPH_SUCCESS);
  ASSERT_EQ(GraphUtils::AddEdge(replacement_data->GetOutControlAnchor(), replacement_abs->GetInDataAnchor(0)),
            GRAPH_SUCCESS);

  std::vector<NodePtr> appended;
  ASSERT_EQ(ReplaceSubgraphAndReport(boundary, std::move(*replace_graph), appended), SUCCESS);
  ASSERT_EQ(appended.size(), 2U);
  ASSERT_EQ(replacement_abs->GetOwnerComputeGraph(), target);
  EXPECT_TRUE(replacement_abs->GetInDataAnchor(0)->GetPeerAnchors().empty());
}

// 替换图节点的 OpDesc 不能被 CopyOpDesc 无损克隆（这里带算子库名）时，右值入口回退为全量拷贝，
// 移入的不再是源节点（与左值路径一致）。
TEST_F(UtestMatchReplacer, RvalueReplaceFallsBackToCopyWhenOpDescNotLosslessCloneable) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() == "abs1") {
      const auto out_nodes = node->GetOutDataNodes();
      boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
    }
  }
  auto builder = es::EsGraphBuilder("replace");
  auto esb_graph = builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(relu, 0);
  esb_graph->SetGraphOutput(relu, 1);
  auto replace_graph = builder.BuildAndReset();
  const auto replacement = GraphUtilsEx::GetComputeGraph(*replace_graph);
  const auto source_nodes = replacement->GetDirectNode();
  for (const auto &node : source_nodes) {
    if (std::string(node->GetTypePtr()) == "Relu") {
      node->GetOpDesc()->SetOpKernelLibName("libopk.so");
      EXPECT_FALSE(GraphUtils::IsOpDescLosslessCloneable(node->GetOpDesc()));
    }
  }

  std::vector<NodePtr> appended;
  EXPECT_EQ(ReplaceSubgraphAndReport(boundary, std::move(*replace_graph), appended), SUCCESS);
  EXPECT_EQ(appended.size(), 1U);
  EXPECT_EQ(appended[0]->GetOwnerComputeGraph(), target_compute_graph);
  EXPECT_EQ(std::find(source_nodes.begin(), source_nodes.end(), appended[0]), source_nodes.end());
}

// 同一张替换图被再次传入时，框架返回失败，目标图保持第一次替换后的状态
TEST_F(UtestMatchReplacer, RvalueReplaceRejectedWhenReplacementIsReused) {
  const auto target = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  const auto build_replacement = []() {
    auto builder = es::EsGraphBuilder("replace");
    auto esb_graph = builder.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto relu = EsRelu(data);
    esb_graph->SetGraphOutput(relu, 0);
    return builder.BuildAndReset();
  };
  auto replace_graph = build_replacement();
  std::vector<NodePtr> first_appended;
  EXPECT_EQ(
      ReplaceSubgraphAndReport(BuildSingleIoNodeBoundary(target, "exp"), std::move(*replace_graph), first_appended),
      SUCCESS);
  EXPECT_EQ(first_appended.size(), 1U);
  EXPECT_EQ(first_appended[0]->GetOwnerComputeGraph(), target);
  const auto signature_after_first_replace = GetNodeTypeOutDegreeSignature(target);

  // 回调再次返回同一张替换图（Graph 的拷贝与其共享底层 ComputeGraph）
  Graph reused_replace_graph(*replace_graph);
  std::vector<NodePtr> second_appended;
  EXPECT_EQ(ReplaceSubgraphAndReport(BuildSingleIoNodeBoundary(target, "relu"), std::move(reused_replace_graph),
                                     second_appended),
            FAILED);
  EXPECT_TRUE(second_appended.empty());
  EXPECT_EQ(GetNodeTypeOutDegreeSignature(target), signature_after_first_replace);

  // 每次返回新建的替换图时，第二次替换正常完成，目标图节点表中没有重复节点
  auto fresh_replace_graph = build_replacement();
  std::vector<NodePtr> fresh_appended;
  EXPECT_EQ(ReplaceSubgraphAndReport(BuildSingleIoNodeBoundary(target, "relu"), std::move(*fresh_replace_graph),
                                     fresh_appended),
            SUCCESS);
  EXPECT_EQ(fresh_appended.size(), 1U);
  EXPECT_EQ(fresh_appended[0]->GetOwnerComputeGraph(), target);
  const auto target_nodes = target->GetDirectNode();
  EXPECT_EQ(std::unordered_set<NodePtr>(target_nodes.begin(), target_nodes.end()).size(), target_nodes.size());
  EXPECT_EQ(std::count_if(target_nodes.begin(), target_nodes.end(),
                          [](const NodePtr &node) { return std::string(node->GetTypePtr()) == "Relu"; }),
            2);
  EXPECT_EQ(std::count_if(target_nodes.begin(), target_nodes.end(),
                          [](const NodePtr &node) { return std::string(node->GetTypePtr()) == "Exp"; }),
            0);
}

// 不带输入的替换图（只有一个常量节点）被再次传入时，拓扑排序仍能通过，框架同样在改动目标图之前返回失败
TEST_F(UtestMatchReplacer, RvalueReplaceRejectedWhenInputlessReplacementIsReused) {
  auto target_builder = es::EsGraphBuilder("target");
  const auto first_const = target_builder.CreateConst(std::vector<int64_t>{1}, std::vector<int64_t>{1});
  const auto second_const = target_builder.CreateConst(std::vector<int64_t>{2}, std::vector<int64_t>{1});
  (void)es::EsGraphBuilder::SetOutput(first_const, 0);
  (void)es::EsGraphBuilder::SetOutput(second_const, 1);
  auto target_graph = target_builder.BuildAndReset();
  const auto target = GraphUtilsEx::GetComputeGraph(*target_graph);
  std::vector<NodePtr> consts;
  for (const auto &node : target->GetDirectNode()) {
    if ((strcmp(node->GetTypePtr(), DATA) != 0) && (strcmp(node->GetTypePtr(), NETOUTPUT) != 0)) {
      consts.emplace_back(node);
    }
  }
  ASSERT_EQ(consts.size(), 2U);
  auto replace_builder = es::EsGraphBuilder("replace");
  (void)es::EsGraphBuilder::SetOutput(replace_builder.CreateConst(std::vector<int64_t>{3}, std::vector<int64_t>{1}), 0);
  auto replace_graph = replace_builder.BuildAndReset();
  const auto source_nodes = GraphUtilsEx::GetComputeGraph(*replace_graph)->GetDirectNode();

  std::vector<NodePtr> first_appended;
  EXPECT_EQ(ReplaceSubgraphAndReport(BuildBoundary({}, {{consts[0], 0}}), std::move(*replace_graph), first_appended),
            SUCCESS);
  EXPECT_EQ(first_appended.size(), 1U);
  EXPECT_NE(std::find(source_nodes.begin(), source_nodes.end(), first_appended[0]), source_nodes.end());
  const auto node_count_after_first_replace = target->GetDirectNode().size();

  Graph reused_replace_graph(*replace_graph);
  std::vector<NodePtr> second_appended;
  EXPECT_EQ(
      ReplaceSubgraphAndReport(BuildBoundary({}, {{consts[1], 0}}), std::move(reused_replace_graph), second_appended),
      FAILED);
  EXPECT_TRUE(second_appended.empty());
  const auto target_nodes = target->GetDirectNode();
  EXPECT_EQ(target_nodes.size(), node_count_after_first_replace);
  EXPECT_EQ(std::unordered_set<NodePtr>(target_nodes.begin(), target_nodes.end()).size(), target_nodes.size());
}

TEST_F(UtestMatchReplacer, ReplaceWithCtxSuccess) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();

  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  CustomPassContext ctx;
  ctx.SetPassName("rewrite_ctx_pass");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, std::move(*replace_graph), ctx), SUCCESS);

  bool has_rewrite_pass_name = false;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    std::vector<std::string> pass_names;
    if (!AttrUtils::GetListStr(node->GetOpDesc(), "pass_name", pass_names)) {
      continue;
    }
    has_rewrite_pass_name = has_rewrite_pass_name ||
                            (std::find(pass_names.begin(), pass_names.end(), "rewrite_ctx_pass") != pass_names.end());
  }
  EXPECT_TRUE(has_rewrite_pass_name);
}

TEST_F(UtestMatchReplacer, ReplaceWithCtxFailedWhenCanFuseFailed) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();

  NodePtr abs_node = nullptr;
  NodePtr exp_node = nullptr;
  NodePtr add_node = nullptr;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "Abs") {
      abs_node = node;
    } else if (node->GetType() == "Exp") {
      exp_node = node;
    } else if (node->GetType() == "Add") {
      add_node = node;
    }
  }
  ASSERT_NE(abs_node, nullptr);
  ASSERT_NE(exp_node, nullptr);
  ASSERT_NE(add_node, nullptr);

  (void)AttrUtils::SetStr(abs_node->GetOpDesc(), public_attr::USER_STREAM_LABEL, "stream_a");
  (void)AttrUtils::SetStr(exp_node->GetOpDesc(), public_attr::USER_STREAM_LABEL, "stream_b");

  SubgraphBoundary boundary = BuildBoundary({{{abs_node, 0}}}, {{add_node, 0}});

  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  CustomPassContext ctx;
  ctx.SetPassName("rewrite_ctx_pass");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, std::move(*replace_graph), ctx), FAILED);
}

TEST_F(UtestMatchReplacer, ReplaceWithCtxFailedWhenReportFuseFailed) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();

  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  CustomPassContext ctx;
  EXPECT_NE(SubgraphRewriter::Replace(boundary, std::move(*replace_graph), ctx), SUCCESS);
}

/**
 * replace with ctx auto-reports structure match and fusion result, match_time/effect_time should be aligned
   target graph:            replacement graph:

         data                   data
          |                      |
        abs1                  relu + abs
        /  \
     exp   relu
       \   /
       add
        |
     netoutput
 */
TEST_F(UtestMatchReplacer, ReplaceWithCtxReportsMatchAndEffectTimes) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();

  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  CustomPassContext ctx;
  ctx.SetPassName("rewrite_ctx_stat_pass");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, std::move(*replace_graph), ctx), SUCCESS);

  const std::string key =
      std::to_string(target_compute_graph->GetSessionID()) + "_" + std::to_string(target_compute_graph->GetGraphID());
  std::map<std::string, fe::FusionInfo> graph_fusion_info_map;
  std::map<std::string, fe::FusionInfo> buffer_fusion_info_map;
  fe::FusionStatisticRecorder::Instance().GetFusionInfo(key, graph_fusion_info_map, buffer_fusion_info_map);
  const auto iter = graph_fusion_info_map.find("rewrite_ctx_stat_pass");
  ASSERT_NE(iter, graph_fusion_info_map.end());
  EXPECT_EQ(iter->second.GetMatchTimes(), 1);
  EXPECT_EQ(iter->second.GetEffectTimes(), 1);
  fe::FusionStatisticRecorder::Instance().GetAndClearFusionInfo(key, graph_fusion_info_map, buffer_fusion_info_map);
}

/**
 * replace with ctx reports structure match before CanFuse, match_time should be counted even if CanFuse failed
   target graph:            replacement graph:

         data                   data
          |                      |
        abs1(stream_a)          relu
        /  \
   exp(stream_b)  relu
       \   /
       add
        |
     netoutput
 */
TEST_F(UtestMatchReplacer, ReplaceWithCtxReportsMatchWhenCanFuseFailed) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();

  NodePtr abs_node = nullptr;
  NodePtr exp_node = nullptr;
  NodePtr add_node = nullptr;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "Abs") {
      abs_node = node;
    } else if (node->GetType() == "Exp") {
      exp_node = node;
    } else if (node->GetType() == "Add") {
      add_node = node;
    }
  }
  ASSERT_NE(abs_node, nullptr);
  ASSERT_NE(exp_node, nullptr);
  ASSERT_NE(add_node, nullptr);

  (void)AttrUtils::SetStr(abs_node->GetOpDesc(), public_attr::USER_STREAM_LABEL, "stream_a");
  (void)AttrUtils::SetStr(exp_node->GetOpDesc(), public_attr::USER_STREAM_LABEL, "stream_b");

  SubgraphBoundary boundary = BuildBoundary({{{abs_node, 0}}}, {{add_node, 0}});

  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  CustomPassContext ctx;
  ctx.SetPassName("rewrite_ctx_stat_cant_fuse_pass");
  EXPECT_EQ(SubgraphRewriter::Replace(boundary, std::move(*replace_graph), ctx), FAILED);

  const std::string key =
      std::to_string(target_compute_graph->GetSessionID()) + "_" + std::to_string(target_compute_graph->GetGraphID());
  std::map<std::string, fe::FusionInfo> graph_fusion_info_map;
  std::map<std::string, fe::FusionInfo> buffer_fusion_info_map;
  fe::FusionStatisticRecorder::Instance().GetFusionInfo(key, graph_fusion_info_map, buffer_fusion_info_map);
  const auto iter = graph_fusion_info_map.find("rewrite_ctx_stat_cant_fuse_pass");
  ASSERT_NE(iter, graph_fusion_info_map.end());
  EXPECT_EQ(iter->second.GetMatchTimes(), 1);
  EXPECT_EQ(iter->second.GetEffectTimes(), 0);
  fe::FusionStatisticRecorder::Instance().GetAndClearFusionInfo(key, graph_fusion_info_map, buffer_fusion_info_map);
}

/**
 * pattern graph:    target graph:          replace graph:
 *
 *    data                data                   data
 *     |                   |                   /     \
 *    abs1                abs1              relu <->  abs
 *   /   \               /  \
 *  exp  relu          exp   relu
 *                       \   /
 *                       add
 *                        |
 *                     netoutput
 *
 *
 */
TEST_F(UtestMatchReplacer, InvalidReplacement_has_cycle) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build boundary
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();
  GraphUtils::AddEdge(NodeAdapter::GNode2Node(relu_r->GetProducer())->GetOutControlAnchor(),
                      NodeAdapter::GNode2Node(abs_r->GetProducer())->GetInControlAnchor());
  GraphUtils::AddEdge(NodeAdapter::GNode2Node(abs_r->GetProducer())->GetOutControlAnchor(),
                      NodeAdapter::GNode2Node(relu_r->GetProducer())->GetInControlAnchor());

  // replace
  gert::GertRuntimeStub runtime_stub;
  EXPECT_NE(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "There may exist cycle on replacement graph") >= 0);
}

/**
 * pattern graph:    target graph:          replace graph:
 *
 *    data                data            data  data
 *     |                   |                 \     \
 *    abs1                abs1              relu   abs
 *   /   \               /  \
 *  exp  relu          exp   relu
 *                       \   /
 *                       add
 *                        |
 *                     netoutput
 *
 *
 */
TEST_F(UtestMatchReplacer, InvalidReplacement_InputSizeNotMatch) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build boundary
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto data_replace1 = EsCreateGraphInput(replace_esb_graph, 1);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace1);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // replace
  gert::GertRuntimeStub runtime_stub;
  EXPECT_NE(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "not equal with Boundary input size") >= 0);
}

/**
 * pattern graph:    target graph:          replace graph:
 *
 *    data                data               data
 *     |                   |                  |
 *    abs1                abs1               relu
 *   /   \               /  \
 *  exp  relu          exp   relu
 *                       \   /
 *                       add
 *                        |
 *                     netoutput
 *
 *
 */
TEST_F(UtestMatchReplacer, InvalidReplacement_OutputSizeNotMatch) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);

  // build boundary
  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  // build replacement graph
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  auto replace_graph = replace_graph_builder.BuildAndReset();

  // replace
  gert::GertRuntimeStub runtime_stub;
  EXPECT_NE(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);
  EXPECT_TRUE(runtime_stub.GetSlogStub().FindLogRegex(DLOG_ERROR, "not equal with Boundary output size") >= 0);
}

/**
 * GNode::SetName 指定的名字作为基名入图，并参考 SuperKernel 拼接规则拼接被替换子图
 * 拓扑首尾节点名后缀（基名_start_<首节点名>_end_<尾节点名>）；边界输入以 abs1 的输入锚点声明，
 * abs1 属于子图内部，被替换子图为 abs1/exp/relu，按拓扑 id 取首尾（首=abs1、尾=relu）
 */
TEST_F(UtestMatchReplacer, ReplacementNodeName_SetNameKept) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();

  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();
  for (const auto &node : GraphUtilsEx::GetComputeGraph(*replace_graph)->GetDirectNode()) {
    if (node->GetType() == "Relu") {
      EXPECT_EQ(node->SetName("my_fused_relu"), ge::GRAPH_SUCCESS);
    }
    if (node->GetType() == "Abs") {
      EXPECT_EQ(node->SetName("my_fused_abs"), ge::GRAPH_SUCCESS);
    }
  }

  EXPECT_EQ(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);

  bool has_my_fused_relu = false;
  bool has_my_fused_abs = false;
  std::string node_names;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    node_names += node->GetName() + ", ";
    has_my_fused_relu = has_my_fused_relu || (node->GetName() == "my_fused_relu_start_abs1_end_relu");
    has_my_fused_abs = has_my_fused_abs || (node->GetName() == "my_fused_abs_start_abs1_end_relu");
  }
  EXPECT_TRUE(has_my_fused_relu) << "actual nodes: " << node_names;
  EXPECT_TRUE(has_my_fused_abs) << "actual nodes: " << node_names;
}

/**
 * 撞名与空名的兜底：拼接后的全名撞图内已有名（netoutput 预占拼接全名）时追加计数
 * （拼接名_<count>），空名以 node 为基名拼接（node_start_<首节点名>_end_<尾节点名>），
 * 替换成功且全图名字唯一
 */
TEST_F(UtestMatchReplacer, ReplacementNodeName_ConflictAndEmptyNameFallBack) {
  ComputeGraphPtr target_compute_graph = gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph();

  SubgraphBoundary boundary;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetName() != "abs1") {
      continue;
    }
    auto out_nodes = node->GetOutDataNodes();
    EXPECT_EQ(out_nodes.size(), 2);
    boundary = BuildBoundary({{{node, 0}}}, {{out_nodes.at(0), 0}, {out_nodes.at(1), 0}});
  }

  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  auto abs_r = EsAbs(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  replace_esb_graph->SetGraphOutput(abs_r, 1);
  auto replace_graph = replace_graph_builder.BuildAndReset();
  for (const auto &node : GraphUtilsEx::GetComputeGraph(*replace_graph)->GetDirectNode()) {
    if (node->GetType() == "Relu") {
      EXPECT_EQ(node->SetName("conflict_relu"), ge::GRAPH_SUCCESS);
    }
    if (node->GetType() == "Abs") {
      EXPECT_EQ(node->SetName(""), ge::GRAPH_SUCCESS);
    }
  }

  // boundary 外的 netoutput 已占用拼接全名（conflict_relu + 首尾后缀），替换节点名需兜底
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "NetOutput") {
      (void)node->GetOpDesc()->SetName("conflict_relu_start_abs1_end_relu");
    }
  }

  EXPECT_EQ(SubgraphRewriter::Replace(boundary, *replace_graph), SUCCESS);

  const std::regex conflict_pattern("conflict_relu_start_abs1_end_relu_[0-9]+");
  const std::regex node_pattern("node_start_abs1_end_relu");
  bool has_conflict_fallback = false;
  bool has_node_fallback = false;
  std::unordered_set<std::string> names;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    EXPECT_TRUE(names.insert(node->GetName()).second) << "duplicate name: " << node->GetName();
    if (node->GetType() == "Relu") {
      has_conflict_fallback = has_conflict_fallback || std::regex_match(node->GetName(), conflict_pattern);
    }
    if (node->GetType() == "Abs") {
      EXPECT_FALSE(node->GetName().empty());
      has_node_fallback = has_node_fallback || std::regex_match(node->GetName(), node_pattern);
    }
  }
  EXPECT_TRUE(has_conflict_fallback);
  EXPECT_TRUE(has_node_fallback);
}

namespace {
// 构造带 in_num 个输入、out_num 个输出的普通节点（端口描述为空 GeTensorDesc）
NodePtr AddPlainNode(const ComputeGraphPtr &graph, const std::string &name, const std::string &type, size_t in_num,
                     size_t out_num) {
  auto op_desc = std::make_shared<OpDesc>(name, type);
  for (size_t i = 0U; i < in_num; ++i) {
    (void)op_desc->AddInputDesc("x" + std::to_string(i), GeTensorDesc());
  }
  for (size_t i = 0U; i < out_num; ++i) {
    (void)op_desc->AddOutputDesc("y" + std::to_string(i), GeTensorDesc());
  }
  return graph->AddNode(op_desc);
}

// 构造替换图 Data → Relu，并把 Relu 节点命名为 name
std::unique_ptr<Graph> BuildReluReplacement(const std::string &name) {
  auto replace_graph_builder = es::EsGraphBuilder("replace");
  auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data_replace = EsCreateGraphInput(replace_esb_graph, 0);
  auto relu_r = EsRelu(data_replace);
  replace_esb_graph->SetGraphOutput(relu_r, 0);
  auto replace_graph = replace_graph_builder.BuildAndReset();
  for (const auto &node : GraphUtilsEx::GetComputeGraph(*replace_graph)->GetDirectNode()) {
    if (node->GetType() == "Relu") {
      EXPECT_EQ(node->SetName(name), ge::GRAPH_SUCCESS);
    }
  }
  return replace_graph;
}
}  // namespace

/**
 * 首尾节点按子图内部的连接关系判定，不依赖建图顺序：先创建 b 再创建 a，连成 data1 → a → b
 * （OpDesc id 为插入序，b 的 id 小于 a），替换 {a, b} 后入图名为 F_start_a_end_b
 */
TEST_F(UtestMatchReplacer, ReplacementNodeName_BoundaryByTopology) {
  auto target_graph = std::make_shared<ComputeGraph>("g");
  const auto data_node = AddPlainNode(target_graph, "data1", "Data", 0U, 1U);
  const auto node_b = AddPlainNode(target_graph, "b", "Relu", 1U, 1U);
  const auto node_a = AddPlainNode(target_graph, "a", "Abs", 1U, 1U);
  ASSERT_EQ(GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), node_a->GetInDataAnchor(0)), ge::GRAPH_SUCCESS);
  ASSERT_EQ(GraphUtils::AddEdge(node_a->GetOutDataAnchor(0), node_b->GetInDataAnchor(0)), ge::GRAPH_SUCCESS);

  auto replace_graph = BuildReluReplacement("F");
  ASSERT_EQ(SubgraphRewriter::Replace(BuildBoundary({{{node_a, 0}}}, {{node_b, 0}}), *replace_graph), SUCCESS);

  EXPECT_NE(target_graph->FindNode("F_start_a_end_b"), nullptr);
  EXPECT_EQ(target_graph->FindNode("F_start_b_end_a"), nullptr);
}

/**
 * 连续替换沿用原始边界名：单节点 x 先被替换为 F，F 再被替换为 G，入图名依次为 F_start_x_end_x、
 * G_start_x_end_x，上一轮的融合节点名不会被再次拼入
 */
TEST_F(UtestMatchReplacer, ReplacementNodeName_CascadeKeepsOriginBoundary) {
  auto target_graph = std::make_shared<ComputeGraph>("g");
  const auto data_node = AddPlainNode(target_graph, "data1", "Data", 0U, 1U);
  const auto node_x = AddPlainNode(target_graph, "x", "Abs", 1U, 1U);
  ASSERT_EQ(GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), node_x->GetInDataAnchor(0)), ge::GRAPH_SUCCESS);

  auto first_replace = BuildReluReplacement("F");
  ASSERT_EQ(SubgraphRewriter::Replace(BuildBoundary({{{node_x, 0}}}, {{node_x, 0}}), *first_replace), SUCCESS);
  const auto fused_node = target_graph->FindNode("F_start_x_end_x");
  ASSERT_NE(fused_node, nullptr);

  auto second_replace = BuildReluReplacement("G");
  ASSERT_EQ(SubgraphRewriter::Replace(BuildBoundary({{{fused_node, 0}}}, {{fused_node, 0}}), *second_replace), SUCCESS);

  EXPECT_NE(target_graph->FindNode("G_start_x_end_x"), nullptr);
  EXPECT_EQ(target_graph->FindNode("F_start_x_end_x"), nullptr);
}

}  // namespace fusion
}  // namespace ge
