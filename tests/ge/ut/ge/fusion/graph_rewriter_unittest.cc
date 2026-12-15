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

#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/constant_utils.h"
#include "common/topo_checker.h"
#include "graph/debug/ge_attr_define.h"

#include "ge/fusion/graph_rewriter.h"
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
