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
#include <atomic>
#include <chrono>
#include <functional>
#include <future>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>
#include "common/share_graph.h"
#include "es_ge_test_ops.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"
#include "graph/utils/op_desc_utils.h"
#include "ge_graph_dsl/graph_dsl.h"

#include "stub/gert_runtime_stub.h"

#include "ge/fusion/pass/pattern_fusion_pass.h"
#include "ge/fusion/pattern.h"
#include "ge/fusion/infer_shape_util.h"
#include "graph/fusion/fusion_pass_internal.h"
#include "graph/fusion/fusion_utils.h"
#include "graph/fusion/pass/pattern_cache.h"
#include "common/topo_checker.h"
#include "register/custom_pass_context_impl.h"
#include "ge/ge_utils.h"
#include "graph/utils/connection_matrix_impl.h"

namespace ge {
namespace fusion {
using namespace ge::es;
namespace {
// Pattern: data -> transdata（多个用例共用的最小匹配图）
PatternUniqPtr BuildSingleTransDataPattern() {
  auto pattern_graph = ge::es::EsGraphBuilder("pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
  esb_graph->SetGraphOutput(transdata, 0);
  return std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
}

// Replacement: data -> relu，所有节点挂 input shape 透传到 output 的 stub infer func。
GraphUniqPtr BuildReluReplacementWithStubInfer() {
  auto replace_graph_builder = ge::es::EsGraphBuilder("replacement");
  auto esb_graph = replace_graph_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto relu = EsRelu(data);
  esb_graph->SetGraphOutput(relu, 0);
  auto replacement_graph = replace_graph_builder.BuildAndReset();
  const auto stub_infer_func = [](Operator &op) {
    auto out_desc = op.GetOutputDesc(0);
    out_desc.SetShape(op.GetInputDesc(0).GetShape());
    op.UpdateOutputDesc((int)0, out_desc);
    return GRAPH_SUCCESS;
  };
  for (const auto &node : GraphUtilsEx::GetComputeGraph(*replacement_graph)->GetDirectNode()) {
    node->GetOpDesc()->AddInferFunc(stub_infer_func);
  }
  return replacement_graph;
}

// 校验融合后图的拓扑：DynamicRNNV3 / x_reshape / y_reshape 的连接关系，以及每个 Relu 的
// 数据 dump 属性；定位到 transdata_4 对应的 Relu 时再比对 input/output shape。
// 返回 true 表示找到了 transdata_4 对应的 Relu 节点。
bool VerifyReplacedTopologyAndShape(const ComputeGraphPtr &graph) {
  bool found_transdata_4 = false;
  for (const auto &node : graph->GetDirectNode()) {
    if (node->GetType() == "DynamicRNNV3") {
      auto checker = gert::NodeTopoChecker(node);
      EXPECT_EQ(checker.StrictConnectFrom({{"Relu"}, {CONSTANT}, {CONSTANT}, {"Relu"}, {"Relu"}, {CONSTANT}}),
                "success");
      EXPECT_EQ(checker.StrictConnectTo(0, {{"Relu"}}), "success");
      EXPECT_EQ(checker.StrictConnectTo(1, {{"Relu"}}), "success");
      EXPECT_EQ(checker.StrictConnectTo(2, {{"Relu"}}), "success");
    } else if (node->GetName() == "x_reshape") {
      EXPECT_EQ(gert::NodeTopoChecker(node).StrictConnectTo(0, {{"Relu"}}), "success");
    } else if (node->GetName() == "y_reshape") {
      EXPECT_EQ(gert::NodeTopoChecker(node).StrictConnectFrom({{"Relu"}, {CONSTANT}}), "success");
    } else if (node->GetType() == "Relu") {
      std::vector<std::string> origin_types;
      EXPECT_TRUE(ge::AttrUtils::GetListStr(node->GetOpDesc(), ATTR_NAME_DATA_DUMP_ORIGIN_OP_TYPES, origin_types));
      EXPECT_EQ(origin_types.size(), 1U);
      EXPECT_STREQ(origin_types[0].c_str(), TRANSDATA);

      std::vector<std::string> origin_op_names;
      ge::AttrUtils::GetListStr(node->GetOpDesc(), ATTR_NAME_DATA_DUMP_ORIGIN_OP_NAMES, origin_op_names);
      if (!origin_op_names.empty() && origin_op_names[0] == "transdata_4") {
        found_transdata_4 = true;
        const std::vector<int64_t> expect_shape = {1, -1, 256};
        const auto in_shape = node->GetOpDesc()->GetInputDesc(0).GetShape();
        const auto out_shape = node->GetOpDesc()->GetOutputDesc(0).GetShape();
        EXPECT_EQ(in_shape.GetDimNum(), expect_shape.size());
        EXPECT_EQ(out_shape.GetDimNum(), expect_shape.size());
        for (size_t i = 0u; i < expect_shape.size(); ++i) {
          EXPECT_EQ(in_shape.GetDim(i), expect_shape[i]);
          EXPECT_EQ(out_shape.GetDim(i), expect_shape[i]);
        }
      }
    }
  }
  return found_transdata_4;
}
}  // namespace

class UtestPatternFusionPass : public testing::Test {
 public:
  static void SetUpTestSuite() {}
  static void TearDownTestSuite() {}
};
/**
 * single node match
 *      data
 *        |
 *     transdata
 *        |
 *       out
 */
TEST_F(UtestPatternFusionPass, SingleNode_1Input_1Output) {
  // define pass
  class TransDataToReluPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      // build pattern graph
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
      esb_graph->SetGraphOutput(transdata, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TransDataToReluPass transdata_2_relu_pass;
  CustomPassContext context;
  EXPECT_EQ(transdata_2_relu_pass.Run(target_graph, context), SUCCESS);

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
      // check attr
      std::vector<std::string> origin_types;
      const bool has_origin_op_attr =
          ge::AttrUtils::GetListStr(node->GetOpDesc(), ATTR_NAME_DATA_DUMP_ORIGIN_OP_TYPES, origin_types);
      EXPECT_TRUE(has_origin_op_attr);
      EXPECT_TRUE(origin_types.size() == 1);
      EXPECT_STREQ(origin_types[0].c_str(), TRANSDATA);
    }
  }

  // check not changed
  EXPECT_EQ(transdata_2_relu_pass.Run(target_graph, context), NOT_CHANGED);
}

TEST_F(UtestPatternFusionPass, SingleNode_1Input_1Output_AfterInfershape) {
  class TransDataToReluPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      patterns.emplace_back(BuildSingleTransDataPattern());
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replacement_graph = BuildReluReplacementWithStubInfer();
      GE_ASSERT_SUCCESS(InferShapeUtil::InferShape(*replacement_graph, *match_result));
      return replacement_graph;
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TransDataToReluPass transdata_2_relu_pass;
  CustomPassContext context;
  EXPECT_EQ(transdata_2_relu_pass.Run(target_graph, context), SUCCESS);

  GraphUtils::DumpGEGraphToOnnx(*target_compute_graph, "after_replace");
  EXPECT_TRUE(VerifyReplacedTopologyAndShape(target_compute_graph));
}

TEST_F(UtestPatternFusionPass, NotMeetRequirement) {
  // define pass
  class TransDataToReluPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      // build pattern graph
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
      esb_graph->SetGraphOutput(transdata, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
      return false;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TransDataToReluPass transdata_2_relu_pass;
  CustomPassContext context;
  EXPECT_EQ(transdata_2_relu_pass.Run(target_graph, context), NOT_CHANGED);
}

TEST_F(UtestPatternFusionPass, RepalceFailed) {
  // define pass
  class TransDataToReluPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      // build pattern graph
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
      esb_graph->SetGraphOutput(transdata, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
      return true;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto data1 = EsCreateGraphInput(esb_graph, 1);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      esb_graph->SetGraphOutput(data1, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TransDataToReluPass transdata_2_relu_pass;
  CustomPassContext context;
  EXPECT_NE(transdata_2_relu_pass.Run(target_graph, context), SUCCESS);
  EXPECT_NE(transdata_2_relu_pass.Run(target_graph, context), NOT_CHANGED);
}

/**
 * single node match
 *      data
 *        |
 *     transdata
 *        |
 *       out
 */
TEST_F(UtestPatternFusionPass, SingleNode_1Input_1Output_EnableIrAttrMatch_NotChange) {
  // define pass
  class TransDataToReluPass : public PatternFusionPass {
   public:
    TransDataToReluPass() : PatternFusionPass(PatternMatcherConfigBuilder().EnableIrAttrMatch().Build()) {}

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      // build pattern graph
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
      esb_graph->SetGraphOutput(transdata, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TransDataToReluPass transdata_2_relu_pass;
  CustomPassContext context;
  EXPECT_EQ(transdata_2_relu_pass.Run(target_graph, context), NOT_CHANGED);
}

// target graph:                       pattern_graph:
//      data0                                data0
//        |                                    |
//       abs      data1                       abs
//      /    \c   /                            |
//    relu     relu1                          relu
//      \     /c  |                            |
//        abs1    |                           abs1
//            \   /                            |
//            add                           netoutput
//             |
//          netoutput
TEST_F(UtestPatternFusionPass, CycleMakerPass_NotChange) {
  // define target graph
  auto target_graph_builder = ge::es::EsGraphBuilder("target");
  auto esb_target_graph = target_graph_builder.GetCGraphBuilder();
  auto data0 = EsCreateGraphInput(esb_target_graph, 0);
  auto data1 = EsCreateGraphInput(esb_target_graph, 1);
  auto abs = EsAbs(data0);
  auto relu = EsRelu(abs);
  auto abs1 = EsAbs(relu);
  auto relu1 = EsRelu(data1);
  auto add = EsAdd(abs1, relu1);
  GraphUtils::AddEdge(NodeAdapter::GNode2Node(abs->GetProducer())->GetOutControlAnchor(),
                      NodeAdapter::GNode2Node(relu1->GetProducer())->GetInControlAnchor());
  GraphUtils::AddEdge(NodeAdapter::GNode2Node(relu1->GetProducer())->GetOutControlAnchor(),
                      NodeAdapter::GNode2Node(abs1->GetProducer())->GetInControlAnchor());
  esb_target_graph->SetGraphOutput(add, 0);
  auto target_graph = std::make_shared<Graph>(*target_graph_builder.BuildAndReset());

  class CycleMakerPass : public PatternFusionPass {
   public:
    // CycleMakerPass() : PatternFusionPass() {}
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto abs1 = EsAbs(EsRelu(EsAbs(data)));
      esb_graph->SetGraphOutput(abs1, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  CycleMakerPass cycle_maker_pass;
  CustomPassContext context;
  EXPECT_EQ(cycle_maker_pass.Run(target_graph, context), NOT_CHANGED);
}

TEST_F(UtestPatternFusionPass, CaptureTensors) {
  // define pass
  class TestPassForCaptureTensors : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      // build pattern graph
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ::ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto data1 = EsCreateGraphInput(esb_graph, 1);
      auto add_tensor = EsAdd(data, data1);
      esb_graph->SetGraphOutput(add_tensor, 0);
      auto graph = pattern_graph.BuildAndReset();
      auto pattern = std::make_unique<Pattern>(std::move(*graph));

      pattern->CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(data->GetProducer())), 0})
          .CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(data1->GetProducer())), 0});
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
      NodeIo capture_io_0;
      NodeIo capture_io_1;
      EXPECT_EQ(match_result->GetCapturedTensor(0, capture_io_0), SUCCESS);
      EXPECT_EQ(match_result->GetCapturedTensor(1, capture_io_1), SUCCESS);
      return true;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ::ge::es::EsGraphBuilder("pattern");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      esb_graph->SetGraphOutput(data, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::AicoreGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TestPassForCaptureTensors test_pass_for_capture_tensors;
  CustomPassContext context;
  test_pass_for_capture_tensors.Run(target_graph, context);
}

TEST_F(UtestPatternFusionPass, CaptureData) {
  // define pass
  class TestPassForCaptureTensors : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      // build pattern graph
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ::ge::es::EsGraphBuilder("pattern");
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

      pattern->CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(shape_const->GetProducer())), 0});
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
      NodeIo capture_io;
      EXPECT_EQ(match_result->GetCapturedTensor(0, capture_io), SUCCESS);
      auto capture_node = capture_io.node;
      TensorDesc tensor_desc;
      EXPECT_EQ(capture_node.GetOutputDesc(0, tensor_desc), GRAPH_SUCCESS);
      return true;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ::ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      esb_graph->SetGraphOutput(data, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TestPassForCaptureTensors test_pass_for_capture_tensors;
  CustomPassContext context;
  test_pass_for_capture_tensors.Run(target_graph, context);
}

TEST_F(UtestPatternFusionPass, GetPatternName) {
  // define pass
  class TestPassForCaptureTensors : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      // build pattern graph
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ::ge::es::EsGraphBuilder("pattern");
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

      pattern->CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(shape_const->GetProducer())), 0});
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
      auto pattern_name = match_result->GetPatternGraph().GetName();
      EXPECT_EQ(pattern_name, "pattern");
      return true;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ::ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      esb_graph->SetGraphOutput(data, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TestPassForCaptureTensors test_pass_for_capture_tensors;
  CustomPassContext context;
  test_pass_for_capture_tensors.Run(target_graph, context);
}

TEST_F(UtestPatternFusionPass, ReplaceOutput_AutoUpdateOutput) {
  // define pass
  class TestPassForReplaceOutput : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      // build pattern graph
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data_1 = EsCreateGraphInput(esb_graph, 0);
      auto data_2 = EsCreateGraphInput(esb_graph, 1);
      auto add = EsAdd(data_1, data_2);
      esb_graph->SetGraphOutput(add, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));

      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
      auto pattern_name = match_result->GetPatternGraph().GetName();
      EXPECT_EQ(pattern_name, "pattern");
      return true;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph_builder = ge::es::EsGraphBuilder("replace");
      auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
      auto data_r_1 = EsCreateGraphInput(replace_esb_graph, 0);
      auto data_r_2 = EsCreateGraphInput(replace_esb_graph, 1);
      auto sub_r = EsSub(data_r_1, data_r_2);
      replace_esb_graph->SetGraphOutput(sub_r, 0);
      return replace_graph_builder.BuildAndReset();
    }
  };

  // build target graph
  DEF_GRAPH(g1) {
    CHAIN(NODE("data1", DATA)->NODE("relu1", RELU)->NODE("add", ADD));
    CHAIN(NODE("data2", DATA)->EDGE(0, 1)->NODE("add"));
  };

  auto target_compute_graph = ToComputeGraph(g1);
  auto net_output = target_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
  ASSERT_EQ(net_output, nullptr);
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  auto compute_output_node = target_compute_graph->FindFirstNodeMatchType("Add");
  auto output_gnode = NodeAdapter::Node2GNode(compute_output_node);
  ASSERT_EQ(target_graph->SetOutputs({{output_gnode, {0}}}), SUCCESS);

  TestPassForReplaceOutput test_pass_for_capture_tensors;
  CustomPassContext context;
  test_pass_for_capture_tensors.Run(target_graph, context);

  net_output = target_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
  ASSERT_NE(net_output, nullptr);
  ASSERT_EQ(net_output->GetInDataNodes().size(), 1U);
  ASSERT_EQ(net_output->GetInDataNodes().at(0)->GetType(), "Sub");
}

TEST_F(UtestPatternFusionPass, ReplceTarget_AutoUpdateTarget) {
  // define pass
  class TestPassForReplaceOutput : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      // build pattern graph
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data_1 = EsCreateGraphInput(esb_graph, 0);
      auto data_2 = EsCreateGraphInput(esb_graph, 1);
      auto add = EsAdd(data_1, data_2);
      esb_graph->SetGraphOutput(add, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));

      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
      auto pattern_name = match_result->GetPatternGraph().GetName();
      EXPECT_EQ(pattern_name, "pattern");
      return true;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph_builder = ge::es::EsGraphBuilder("replace");
      auto replace_esb_graph = replace_graph_builder.GetCGraphBuilder();
      auto data_r_1 = EsCreateGraphInput(replace_esb_graph, 0);
      auto data_r_2 = EsCreateGraphInput(replace_esb_graph, 1);
      auto sub_r = EsSub(data_r_1, data_r_2);
      replace_esb_graph->SetGraphOutput(sub_r, 0);
      return replace_graph_builder.BuildAndReset();
    }
  };

  // build target graph
  DEF_GRAPH(g1) {
    CHAIN(NODE("data1", DATA)->NODE("relu1", RELU)->NODE("add", ADD));
    CHAIN(NODE("data2", DATA)->EDGE(0, 1)->NODE("add"));
  };

  auto target_compute_graph = ToComputeGraph(g1);
  auto net_output = target_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
  ASSERT_EQ(net_output, nullptr);
  auto compute_output_node = target_compute_graph->FindFirstNodeMatchType("Add");
  auto target_operator = OpDescUtils::CreateOperatorFromNode(compute_output_node);
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  target_graph->SetTargets({target_operator});
  net_output = target_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
  ASSERT_NE(net_output, nullptr);

  TestPassForReplaceOutput test_pass_for_capture_tensors;
  CustomPassContext context;
  test_pass_for_capture_tensors.Run(target_graph, context);

  auto sub = target_compute_graph->FindFirstNodeMatchType(SUB);
  ASSERT_NE(sub, nullptr);
  ASSERT_EQ(sub->GetOutControlNodes().size(), 1U);
  ASSERT_EQ(sub->GetOutControlNodes().at(0)->GetOutControlNodes().at(0)->GetType(), NETOUTPUT);
}
// DEBUG 级别下的兜底判环（pattern_fusion_run.cc:87-88）：一次成功的融合使 is_changed=true，
// 而图里已存在前置 WillCauseCycleIfFuse 局部判环漏掉的环（这里人为在与融合无关的区域注入
// 一条反向控制边构造环），TopologicalSorting 失败，guard 命中 GELOGE 并返回 FAILED。
TEST_F(UtestPatternFusionPass, CycleGuard_DebugLevel_DetectsCyclicGraph) {
  // 打开 DEBUG 级别，使 IsLogEnable(GE_MODULE_NAME, DLOG_DEBUG) 为真。
  // 用 RAII 保证无论用例是否中途 ASSERT 失败都会复位，避免 DEBUG 级别泄漏到同一二进制内的
  // 其它用例（否则会误触它们的 cycle guard 造成连锁失败）。
  dlog_setlevel(GE_MODULE_NAME, DLOG_DEBUG, 1);
  struct DlogLevelGuard {
    ~DlogLevelGuard() {
      dlog_setlevel(GE_MODULE_NAME, DLOG_ERROR, 0);
    }
  } dlog_level_guard;

  class TransDataToReluPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
      esb_graph->SetGraphOutput(transdata, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      auto replace_graph = ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  // 在与 transdata 融合路径无关的两个节点之间人为构造一对互相指向的控制边，制造全图环。
  // WillCauseCycleIfFuse 只对融合节点集合做局部判环，不会发现这个环。
  NodePtr drnn = nullptr;
  NodePtr net_output = nullptr;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == "DynamicRNNV3") {
      drnn = node;
    }
    if (node->GetType() == NETOUTPUT) {
      net_output = node;
    }
  }
  ASSERT_NE(drnn, nullptr);
  ASSERT_NE(net_output, nullptr);
  // net_output -> drnn 的反向控制边，与已有 drnn -> ... -> net_output 形成环。
  (void)GraphUtils::AddEdge(net_output->GetOutControlAnchor(), drnn->GetInControlAnchor());
  ASSERT_NE(target_compute_graph->TopologicalSorting(), GRAPH_SUCCESS);

  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  TransDataToReluPass transdata_2_relu_pass;
  CustomPassContext context;
  // 融合成功(is_changed) + DEBUG + 全图有环 => 命中 cycle guard，返回 FAILED。
  auto ret = transdata_2_relu_pass.Run(target_graph, context);
  EXPECT_EQ(ret, FAILED);
}

// CanFuse 预检（pattern_fusion_run.cc）：待融合节点 USER_STREAM_LABEL 冲突导致 IsSupportFuse
// 失败时，跳过该匹配继续扫描，Run 返回 NOT_CHANGED、Replacement 钩子不被调用、图保持不变，
// 而不是走到 SubgraphRewriter::Replace 内部的 IsSupportFuse 断言使整个 pass 失败。
TEST_F(UtestPatternFusionPass, CanFuseSkipOnConflictStreamLabel) {
  class TransDataChainToReluPass : public PatternFusionPass {
   public:
    bool replacement_called = false;

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      auto pattern_graph = ge::es::EsGraphBuilder("pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata_1 = EsTransData(data, "0", "29", 0, 0, 0);
      auto transdata_2 = EsTransData(transdata_1, "0", "29", 0, 0, 0);
      esb_graph->SetGraphOutput(transdata_2, 0);
      patterns.emplace_back(std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset())));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      replacement_called = true;
      auto replace_graph = ge::es::EsGraphBuilder("replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_graph_builder = ge::es::EsGraphBuilder("target");
  auto target_esb_graph = target_graph_builder.GetCGraphBuilder();
  auto target_data = EsCreateGraphInput(target_esb_graph, 0);
  auto trans0 = EsTransData(target_data, "0", "29", 0, 0, 0);
  auto trans1 = EsTransData(trans0, "0", "29", 0, 0, 0);
  target_esb_graph->SetGraphOutput(trans1, 0);
  GraphPtr target_graph = target_graph_builder.BuildAndReset();
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);
  std::vector<NodePtr> trans_nodes;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), TRANSDATA) == 0) {
      trans_nodes.emplace_back(node);
    }
  }
  ASSERT_EQ(trans_nodes.size(), 2U);
  // 匹配到的两个节点流标签冲突，IsSupportFuse 判定不可融合。
  (void)AttrUtils::SetStr(trans_nodes[0]->GetOpDesc(), public_attr::USER_STREAM_LABEL, "stream_a");
  (void)AttrUtils::SetStr(trans_nodes[1]->GetOpDesc(), public_attr::USER_STREAM_LABEL, "stream_b");

  TransDataChainToReluPass transdata_chain_2_relu_pass;
  CustomPassContext context;
  EXPECT_EQ(transdata_chain_2_relu_pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_FALSE(transdata_chain_2_relu_pass.replacement_called);
  size_t transdata_count_after_run = 0U;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    EXPECT_STRNE(node->GetTypePtr(), "Relu");
    if (strcmp(node->GetTypePtr(), TRANSDATA) == 0) {
      transdata_count_after_run++;
    }
  }
  EXPECT_EQ(transdata_count_after_run, 2U);
}

TEST_F(UtestPatternFusionPass, RecordOriginOpAttrAfterReplace) {
  class TransDataToReluPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      patterns.emplace_back(BuildSingleTransDataPattern());
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      return BuildReluReplacementWithStubInfer();
    }
  };

  putenv(const_cast<char *>("DUMP_GE_GRAPH=2"));
  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
  std::set<std::string> transdata_names;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (node->GetType() == TRANSDATA) {
      transdata_names.insert(node->GetName());
    }
  }
  ASSERT_FALSE(transdata_names.empty());

  CustomPassContext context;
  context.SetPassName("TransDataToReluPass");
  TransDataToReluPass transdata_2_relu_pass;
  EXPECT_EQ(transdata_2_relu_pass.Run(target_graph, context), SUCCESS);

  std::set<std::string> recorded_names;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    std::shared_ptr<std::unordered_map<std::string, std::vector<std::vector<std::string>>>> op_attrs_map = nullptr;
    op_attrs_map = node->GetOpDesc()->TryGetExtAttr(ATTR_NAME_ORIGIN_OP_ATTRS_MAP, op_attrs_map);
    if (node->GetType() == "Relu") {
      ASSERT_NE(op_attrs_map, nullptr);
      ASSERT_EQ(op_attrs_map->size(), 1U);
      const auto iter = op_attrs_map->find("TransDataToReluPass");
      ASSERT_NE(iter, op_attrs_map->end());
      ASSERT_EQ(iter->second.size(), 1U);
      ASSERT_EQ(iter->second[0].size(), 2U);
      EXPECT_STREQ(iter->second[0][1].c_str(), TRANSDATA);
      recorded_names.insert(iter->second[0][0]);
    } else {
      EXPECT_EQ(op_attrs_map, nullptr);
    }
  }
  EXPECT_EQ(recorded_names, transdata_names);
  unsetenv("DUMP_GE_GRAPH");
}

// ==================== 类型预剪枝（pattern 任一输出类型在目标图中不存在即跳过） ====================

namespace {
// 目标图：data → transdata → netoutput（无 Exp 节点）
GraphPtr BuildTransDataOnlyTargetGraph() {
  auto target_graph_builder = ge::es::EsGraphBuilder("p1_prune_target");
  auto esb_target = target_graph_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_target, 0);
  auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
  esb_target->SetGraphOutput(transdata, 0);
  return target_graph_builder.BuildAndReset();
}
class SelfChainTransDataPass : public PatternFusionPass {
 public:
  int32_t meet_count = 0;
  int32_t replace_count = 0;
  std::vector<std::string> matched_names;

 protected:
  std::vector<PatternUniqPtr> Patterns() override {
    auto pattern_graph = ge::es::EsGraphBuilder("p1_self_chain_pattern");
    auto esb_graph = pattern_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(transdata, 0);
    auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
    std::vector<PatternUniqPtr> patterns;
    patterns.emplace_back(std::move(pattern));
    return patterns;
  }
  bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
    ++meet_count;
    const auto &matched_nodes = match_result->GetMatchedNodes();
    const auto matched_node = NodeAdapter::GNode2Node(matched_nodes.at(0));
    matched_names.emplace_back((matched_node == nullptr) ? std::string("null")
                                                         : std::string(matched_node->GetNamePtr()));
    return replace_count < 2;
  }
  std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &match_result) override {
    ++replace_count;
    auto replace_graph = ge::es::EsGraphBuilder("p1_self_chain_replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto trans_a = EsTransData(data, "0", "29", 0, 0, 0);
    auto trans_b = EsTransData(trans_a, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(trans_b, 0);
    return replace_graph.BuildAndReset();
  }
};
}  // namespace

// pattern 输出类型 Exp 在目标图中不存在 → 类型预剪枝直接跳过（不构造 matcher、不进匹配循环、
// Replacement 钩子不被调用），Run 返回 NOT_CHANGED。
TEST_F(UtestPatternFusionPass, TypePrePrune_SkipPatternWithAbsentOutputType) {
  class ExpNeverMatchPass : public PatternFusionPass {
   public:
    bool replacement_called = false;

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      auto pattern_graph = ge::es::EsGraphBuilder("p1_prune_pattern_exp");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto exp = EsExp(data, 0, 0, 0);
      esb_graph->SetGraphOutput(exp, 0);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      std::vector<PatternUniqPtr> patterns;
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      replacement_called = true;
      auto replace_graph = ge::es::EsGraphBuilder("p1_prune_replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_graph = BuildTransDataOnlyTargetGraph();
  ExpNeverMatchPass exp_never_match_pass;
  CustomPassContext context;
  EXPECT_EQ(exp_never_match_pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_FALSE(exp_never_match_pass.replacement_called);
}

// 多输出 pattern：输出 {TransData, Exp}，目标图只有 TransData → 任一输出类型缺失即剪枝
// （多输出完整匹配要求每个输出均有候选，缺一必 0 命中），与基线 0 命中结果一致。
TEST_F(UtestPatternFusionPass, TypePrePrune_MultiOutputAnyTypeAbsentPruned) {
  class MultiOutputPartialTypePass : public PatternFusionPass {
   public:
    bool replacement_called = false;

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      auto pattern_graph = ge::es::EsGraphBuilder("p1_prune_pattern_multi");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
      auto exp = EsExp(data, 0, 0, 0);
      esb_graph->SetGraphOutput(transdata, 0);
      esb_graph->SetGraphOutput(exp, 1);
      auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
      std::vector<PatternUniqPtr> patterns;
      patterns.emplace_back(std::move(pattern));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const unique_ptr<MatchResult> &match_result) override {
      replacement_called = true;
      auto replace_graph = ge::es::EsGraphBuilder("p1_prune_replacement_multi");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  auto target_graph = BuildTransDataOnlyTargetGraph();
  MultiOutputPartialTypePass multi_output_partial_type_pass;
  CustomPassContext context;
  EXPECT_EQ(multi_output_partial_type_pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_FALSE(multi_output_partial_type_pass.replacement_called);
}

// ==================== 替换 Δ 增量通知（新节点按插入顺序成为候选） ====================
// 自链场景：pattern = 单 TransData 节点，replacement = Data→TransData_A→TransData_B 链
// （每次替换向目标图插入 2 个 TransData 新节点，经 NotifyGraphAppended 按插入顺序追加为候选）。
// 断言：
//  1) 替换后 matcher 的后续 MatchNext 能命中 Δ 新节点（增量可见）；
//  2) 命中顺序 = Δ 插入顺序（[Δ1_A, Δ1_B, Δ2_C, Δ2_D]，与基线全量重扫发现顺序一致）：
//     Δ1 的新节点名内嵌被替换节点名（Δ 命名含 subgraph 后缀），Δ2 沿用 Δ1_A 记录的原始边界名；
//  3) MeetRequirements 控制最多替换 2 次防止自链不终止，验证 match/effect 计数。
TEST_F(UtestPatternFusionPass, ReplacementDelta_AppendedAsCandidatesInOrder) {
  auto target_graph = BuildTransDataOnlyTargetGraph();
  SelfChainTransDataPass self_chain_pass;
  CustomPassContext context;
  EXPECT_EQ(self_chain_pass.Run(target_graph, context), SUCCESS);

  // 匹配序列：原始节点 + Δ1 两节点（按插入序）+ Δ2 两节点（按插入序）
  EXPECT_EQ(self_chain_pass.meet_count, 5);
  EXPECT_EQ(self_chain_pass.replace_count, 2);
  ASSERT_EQ(self_chain_pass.matched_names.size(), 5U);
  EXPECT_EQ(std::set<std::string>(self_chain_pass.matched_names.begin(), self_chain_pass.matched_names.end()).size(),
            5U);
  // Δ1 两个名字内嵌原始节点名（Δ1 的 subgraph 后缀 = 被替换的原始节点）
  for (size_t i = 1U; i <= 2U; ++i) {
    EXPECT_NE(self_chain_pass.matched_names[i].find(self_chain_pass.matched_names[0]), std::string::npos);
  }
  // Δ2 两个名字沿用 Δ1_A 记录的原始边界名（避免级联替换时名字嵌套增长）
  for (size_t i = 3U; i <= 4U; ++i) {
    EXPECT_NE(self_chain_pass.matched_names[i].find(self_chain_pass.matched_names[0]), std::string::npos);
  }
  // 终态：目标图剩余 3 个 TransData（Δ1_B、Δ2_C、Δ2_D），原节点与 Δ1_A 已被替换移除
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);
  size_t transdata_count = 0U;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), TRANSDATA) == 0) {
      transdata_count++;
    }
  }
  EXPECT_EQ(transdata_count, 3U);
}

// ==================== 多 pattern 共享索引：后序 pattern 扫描前序 pattern 已释放的桶条目 ====================
// PassFusionIndex 跨 pattern 存活，而桶条目为非拥有弱引用：前序 pattern 替换掉的节点会在其
// matcher / match_result / 已验证 boundary 析构时被释放，后序 pattern 新建 matcher 时水位从 0
// 重新全量扫桶，必须安全跳过这些已释放条目（桶持裸指针时此处为 heap-use-after-free，ASAN 可复现），
// 且不能因此漏掉仍然存活的候选。
// 目标图：data → transdata_a → transdata_b → netoutput；两个 pattern 均为单 TransData，
// replacement 为单 TransData（1:1 替换）。
//  - pattern[0] 只接受第 1 次匹配：transdata_a 被替换为 a' 并移出目标图，随后随 matcher 析构被释放；
//    其匹配序列为 a / b / a'（Δ 增量可见），共 3 次 MeetRequirements；
//  - pattern[1] 重新从水位 0 扫桶：a 已释放（跳过），b / a' 存活 → 各命中一次，共 2 次。
namespace {
GraphPtr BuildTransDataChainTargetGraph() {
  auto target_graph_builder = ge::es::EsGraphBuilder("multi_idx_target");
  auto esb_target = target_graph_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_target, 0);
  auto transdata_a = EsTransData(data, "0", "29", 0, 0, 0);
  auto transdata_b = EsTransData(transdata_a, "0", "29", 0, 0, 0);
  esb_target->SetGraphOutput(transdata_b, 0);
  return target_graph_builder.BuildAndReset();
}

std::unique_ptr<Pattern> BuildNamedTransDataPattern(const char *const pattern_name) {
  auto pattern_graph = ge::es::EsGraphBuilder(pattern_name);
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
  esb_graph->SetGraphOutput(transdata, 0);
  return std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
}

class MultiPatternSharedIndexPass : public PatternFusionPass {
 public:
  int32_t meet_count_first = 0;
  int32_t meet_count_second = 0;
  int32_t replace_count = 0;

 protected:
  std::vector<PatternUniqPtr> Patterns() override {
    std::vector<PatternUniqPtr> patterns;
    patterns.emplace_back(BuildNamedTransDataPattern("multi_idx_pattern_first"));
    patterns.emplace_back(BuildNamedTransDataPattern("multi_idx_pattern_second"));
    return patterns;
  }
  bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
    auto pattern_name = match_result->GetPatternGraph().GetName();
    if (pattern_name == "multi_idx_pattern_first") {
      ++meet_count_first;
      // 只接受第 1 次匹配，使 transdata_a 被替换移出目标图
      return replace_count < 1;
    }
    ++meet_count_second;
    // 第二个 pattern 只观测候选可见性，不做替换
    return false;
  }
  std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &match_result) override {
    ++replace_count;
    auto replace_graph = ge::es::EsGraphBuilder("multi_idx_replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(transdata, 0);
    return replace_graph.BuildAndReset();
  }
};
}  // namespace

TEST_F(UtestPatternFusionPass, MultiPatternPass_SecondPatternSkipsFreedBucketEntries) {
  auto target_graph = BuildTransDataChainTargetGraph();
  MultiPatternSharedIndexPass multi_pattern_pass;
  CustomPassContext context;
  EXPECT_EQ(multi_pattern_pass.Run(target_graph, context), SUCCESS);

  // pattern[0]：命中 transdata_a / transdata_b / Δ 新节点 a'，仅第 1 次做替换
  EXPECT_EQ(multi_pattern_pass.replace_count, 1);
  EXPECT_EQ(multi_pattern_pass.meet_count_first, 3);
  // pattern[1]：桶内 transdata_a 已随 pattern[0] 的 matcher 析构而释放，必须被安全跳过；
  // 仍存活的 transdata_b 与 a' 各命中一次——既不越界访问也不漏候选
  EXPECT_EQ(multi_pattern_pass.meet_count_second, 2);

  // 终态：目标图剩 transdata_b 与 a' 两个 TransData
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);
  size_t transdata_count = 0U;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), TRANSDATA) == 0) {
      transdata_count++;
    }
  }
  EXPECT_EQ(transdata_count, 2U);
}

// ==================== 多 pattern 共享索引：后序 pattern 的候选顺序与全图重扫一致 ====================
// 前序 pattern 替换产生的新节点在目标图中插在被替换节点的位置（图中部），而索引的增量维护是
// 追加到桶尾。索引在每个 pattern 起点按当前图序重建，故后序 pattern 从水位 0 消费整桶时，
// 命中顺序必须与当场遍历目标图的顺序逐项一致（即全图重扫路径的候选发现顺序）。
// 目标图：data → transdata_a → transdata_b → transdata_c → netoutput；两个 pattern 均为单
// TransData，replacement 亦为单 TransData（1:1 替换）。
//  - pattern[0] 只接受第 1 次匹配：transdata_a 被替换，新节点落在图中部（原 a 的位置），
//    目标图变为 data → a' → transdata_b → transdata_c → netoutput；
//  - pattern[1] 不做替换，仅记录命中顺序。若索引未在每个 pattern 起点重建，其命中顺序将是
//    transdata_b / transdata_c / a'（桶尾追加序），与图序 a' / transdata_b / transdata_c 不符。
namespace {
GraphPtr BuildThreeTransDataChainTargetGraph() {
  auto target_graph_builder = ge::es::EsGraphBuilder("order_sync_target");
  auto esb_target = target_graph_builder.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_target, 0);
  auto transdata_a = EsTransData(data, "0", "29", 0, 0, 0);
  auto transdata_b = EsTransData(transdata_a, "0", "29", 0, 0, 0);
  auto transdata_c = EsTransData(transdata_b, "0", "29", 0, 0, 0);
  esb_target->SetGraphOutput(transdata_c, 0);
  return target_graph_builder.BuildAndReset();
}

std::vector<std::string> CollectTransDataNamesInGraphOrder(const GraphPtr &graph) {
  std::vector<std::string> transdata_names;
  const auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  for (const auto &node : compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), TRANSDATA) == 0) {
      transdata_names.emplace_back(node->GetNamePtr());
    }
  }
  return transdata_names;
}

class MultiPatternCandidateOrderPass : public PatternFusionPass {
 public:
  int32_t replace_count = 0;
  int32_t meet_count_first = 0;
  bool graph_order_snapshotted = false;
  std::vector<std::string> graph_order_at_second_pattern;
  std::vector<std::string> second_pattern_match_order;
  // 由用例在 Run 前设置：pattern[1] 首次回调时用它快照当时的目标图顺序
  GraphPtr observed_target_graph;

 protected:
  std::vector<PatternUniqPtr> Patterns() override {
    std::vector<PatternUniqPtr> patterns;
    patterns.emplace_back(BuildNamedTransDataPattern("order_pattern_first"));
    patterns.emplace_back(BuildNamedTransDataPattern("order_pattern_second"));
    return patterns;
  }
  bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result) override {
    auto pattern_name = match_result->GetPatternGraph().GetName();
    if (pattern_name == "order_pattern_first") {
      ++meet_count_first;
      // 只接受第 1 次匹配，使 transdata_a 被替换、新节点落在图中部
      return replace_count < 1;
    }
    if (!graph_order_snapshotted) {
      graph_order_snapshotted = true;
      graph_order_at_second_pattern = CollectTransDataNamesInGraphOrder(observed_target_graph);
    }
    const auto &matched_nodes = match_result->GetMatchedNodes();
    const auto matched_node = NodeAdapter::GNode2Node(matched_nodes.at(0));
    second_pattern_match_order.emplace_back((matched_node == nullptr) ? std::string("null")
                                                                      : std::string(matched_node->GetNamePtr()));
    // 第二个 pattern 只观测命中顺序，不做替换
    return false;
  }
  std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &match_result) override {
    ++replace_count;
    auto replace_graph = ge::es::EsGraphBuilder("order_sync_replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(transdata, 0);
    return replace_graph.BuildAndReset();
  }
};
}  // namespace

TEST_F(UtestPatternFusionPass, MultiPatternPass_SecondPatternCandidateOrderFollowsGraphOrder) {
  auto target_graph = BuildThreeTransDataChainTargetGraph();
  MultiPatternCandidateOrderPass order_pass;
  order_pass.observed_target_graph = target_graph;
  CustomPassContext context;
  EXPECT_EQ(order_pass.Run(target_graph, context), SUCCESS);

  // pattern[0]：命中 transdata_a / transdata_b / transdata_c / 新节点 a'，仅第 1 次做替换
  EXPECT_EQ(order_pass.replace_count, 1);
  EXPECT_EQ(order_pass.meet_count_first, 4);

  // pattern[1]：命中 3 次，且命中顺序与"当场遍历目标图"的顺序逐项一致
  ASSERT_TRUE(order_pass.graph_order_snapshotted);
  ASSERT_EQ(order_pass.second_pattern_match_order.size(), 3U);
  EXPECT_EQ(order_pass.second_pattern_match_order, order_pass.graph_order_at_second_pattern);
}

// ==================== 内部替换入口出参 = backup 拷贝中实际移入目标图的节点 ====================
// ReplaceSubgraphAndReport 出参必须为目标图内节点（owner 为目标图），且与用户返回的 replacement
// graph 节点指针不同（真正移入的是 CopyComputeGraph backup 拷贝中的节点）。
TEST_F(UtestPatternFusionPass, ReplaceSubgraphAndReport_ReturnsTargetGraphBackupNodes) {
  auto target_graph = BuildTransDataOnlyTargetGraph();
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);
  NodePtr trans_node = nullptr;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), TRANSDATA) == 0) {
      trans_node = node;
      break;
    }
  }
  ASSERT_NE(trans_node, nullptr);

  auto boundary = FusionUtils::BuildSubgraphBoundaryFromNode(trans_node);
  ASSERT_NE(boundary, nullptr);

  auto replace_graph_builder = ge::es::EsGraphBuilder("p1_report_replacement");
  auto replace_esb = replace_graph_builder.GetCGraphBuilder();
  auto replace_data = EsCreateGraphInput(replace_esb, 0);
  auto replace_relu = EsRelu(replace_data);
  replace_esb->SetGraphOutput(replace_relu, 0);
  auto replacement_graph = replace_graph_builder.BuildAndReset();
  const auto replacement_compute_graph = GraphUtilsEx::GetComputeGraph(*replacement_graph);
  NodePtr user_graph_relu = nullptr;
  for (const auto &node : replacement_compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), "Relu") == 0) {
      user_graph_relu = node;
      break;
    }
  }
  ASSERT_NE(user_graph_relu, nullptr);

  std::vector<NodePtr> appended_nodes;
  ASSERT_EQ(ReplaceSubgraphAndReport(*boundary, *replacement_graph, appended_nodes), SUCCESS);
  ASSERT_EQ(appended_nodes.size(), 1U);
  // 出参节点类型正确、归属目标图、非用户 replacement graph 指针（backup 拷贝）
  EXPECT_STREQ(appended_nodes[0]->GetTypePtr(), "Relu");
  EXPECT_EQ(appended_nodes[0]->GetOwnerComputeGraph(), target_compute_graph);
  EXPECT_NE(appended_nodes[0].get(), user_graph_relu.get());
  // 原节点已被移除，新节点在目标图中
  bool appended_in_target = false;
  size_t transdata_count = 0U;
  for (const auto &node : target_compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), TRANSDATA) == 0) {
      transdata_count++;
    }
    if (node == appended_nodes[0]) {
      appended_in_target = true;
    }
  }
  EXPECT_EQ(transdata_count, 0U);
  EXPECT_TRUE(appended_in_target);
}

// ==================== pattern 进程级缓存 ====================
namespace {
class CountingTransDataToReluPass : public PatternFusionPass {
 public:
  int32_t patterns_build_count = 0;

 protected:
  std::vector<PatternUniqPtr> Patterns() override {
    ++patterns_build_count;
    auto pattern_graph = ge::es::EsGraphBuilder("p2_cache_pattern");
    auto esb_graph = pattern_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(transdata, 0);
    auto pattern = std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset()));
    std::vector<PatternUniqPtr> patterns;
    patterns.emplace_back(std::move(pattern));
    return patterns;
  }
  std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &match_result) override {
    auto replace_graph = ge::es::EsGraphBuilder("p2_cache_replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto relu = EsRelu(data);
    esb_graph->SetGraphOutput(relu, 0);
    return replace_graph.BuildAndReset();
  }
};

size_t CountDirectNodesOfType(const GraphPtr &graph, const char *const type) {
  size_t count = 0U;
  const auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  for (const auto &node : compute_graph->GetDirectNode()) {
    if (strcmp(node->GetTypePtr(), type) == 0) {
      ++count;
    }
  }
  return count;
}
}  // namespace

// 同名 pass 的 Patterns() 进程内至多执行一次：显式设置 pass_name 后，多次 Run 复用缓存条目。
TEST_F(UtestPatternFusionPass, PatternCache_ReuseAcrossRuns_PatternsBuiltOnce) {
  PatternCache::GetInstance().Clear();
  const auto probe =
      PatternCache::GetInstance().GetOrBuild("P2PatternCacheProbeKey", []() { return std::vector<PatternUniqPtr>{}; });
  ASSERT_NE(probe, nullptr);
  ASSERT_EQ(probe->size(), 0U);
  CountingTransDataToReluPass cache_pass;
  auto target_graph = BuildTransDataOnlyTargetGraph();
  CustomPassContext context;
  context.SetPassName("P2PatternCacheCountingPass");
  // 首次 Run 替换成功（SUCCESS）；此后图上已无 TransData（被替换为 Relu），后续 Run 经
  // 类型预剪枝直接返回 NOT_CHANGED——断言多次 Run 复用同一缓存条目（Patterns() 只构建一次）
  EXPECT_EQ(cache_pass.Run(target_graph, context), SUCCESS);
  EXPECT_EQ(cache_pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_EQ(cache_pass.Run(target_graph, context), NOT_CHANGED);
  // 命中缓存不再调用 Patterns()：三次 Run 只构建一次
  EXPECT_EQ(cache_pass.patterns_build_count, 1);
  PatternCache::GetInstance().Clear();
}

// 空 pattern 集不写缓存：每次 Run 重新调用 Patterns()（与失败重试语义一致）。
TEST_F(UtestPatternFusionPass, PatternCache_EmptyPatternsNotCached) {
  PatternCache::GetInstance().Clear();
  class EmptyPatternsPass : public PatternFusionPass {
   public:
    int32_t patterns_build_count = 0;

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      ++patterns_build_count;
      return {};
    }
    std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &match_result) override {
      return nullptr;
    }
  };
  EmptyPatternsPass empty_pass;
  auto target_graph = BuildTransDataOnlyTargetGraph();
  CustomPassContext context;
  context.SetPassName("P2PatternCacheEmptyPass");
  EXPECT_EQ(empty_pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_EQ(empty_pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_EQ(empty_pass.patterns_build_count, 2);
  PatternCache::GetInstance().Clear();
}

// Clear() 清空进程级缓存后，下一次 GetOrBuild 应重新执行 build_fn；
// 清空前拿到的 shared_ptr 仍然有效。
TEST_F(UtestPatternFusionPass, PatternCache_ClearAllowsRebuild) {
  PatternCache::GetInstance().Clear();
  std::atomic<int32_t> build_count{0};
  const auto build_fn = [&build_count]() {
    ++build_count;
    return std::vector<PatternUniqPtr>{};
  };
  const auto first = PatternCache::GetInstance().GetOrBuild("P2ClearKey", build_fn);
  ASSERT_NE(first, nullptr);

  PatternCache::GetInstance().Clear();
  const auto second = PatternCache::GetInstance().GetOrBuild("P2ClearKey", build_fn);
  ASSERT_NE(second, nullptr);
  EXPECT_EQ(build_count.load(), 2);
  EXPECT_NE(first.get(), second.get());
  PatternCache::GetInstance().Clear();
}

// 空 pass_name 旁路缓存：不设置 pass_name 时每次 Run 均调用 Patterns()，不产生串扰。
TEST_F(UtestPatternFusionPass, PatternCache_EmptyPassNameBypassesCache) {
  PatternCache::GetInstance().Clear();
  CountingTransDataToReluPass anonymous_pass;
  auto target_graph = BuildTransDataOnlyTargetGraph();
  CustomPassContext context;  // 不 SetPassName
  // 空名旁路缓存：每次 Run 均调用 Patterns()（不缓存不串扰）；首次替换后图上无匹配结构，
  // 第二次 Run 为 NOT_CHANGED
  EXPECT_EQ(anonymous_pass.Run(target_graph, context), SUCCESS);
  EXPECT_EQ(anonymous_pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_EQ(anonymous_pass.patterns_build_count, 2);
  PatternCache::GetInstance().Clear();
}

// 并发 GetOrBuild 同一 key：build_fn 只执行一次（锁内构建），各线程拿到同一条目。
TEST_F(UtestPatternFusionPass, PatternCache_ConcurrentGetOrBuildBuildsOnce) {
  PatternCache::GetInstance().Clear();
  constexpr int32_t kThreadNum = 8;
  std::atomic<int32_t> build_count{0};
  const auto build_fn = [&build_count]() {
    ++build_count;
    auto pattern_graph = ge::es::EsGraphBuilder("p2_cache_concurrent_pattern");
    auto esb_graph = pattern_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(transdata, 0);
    std::vector<PatternUniqPtr> patterns;
    patterns.emplace_back(std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset())));
    return patterns;
  };
  std::vector<std::thread> workers;
  std::vector<std::shared_ptr<const std::vector<PatternUniqPtr>>> results(kThreadNum);
  for (int32_t i = 0; i < kThreadNum; ++i) {
    workers.emplace_back(
        [&, i]() { results[i] = PatternCache::GetInstance().GetOrBuild("P2PatternCacheConcurrentKey", build_fn); });
  }
  for (auto &worker : workers) {
    worker.join();
  }
  EXPECT_EQ(build_count.load(), 1);
  for (const auto &entry : results) {
    ASSERT_NE(entry, nullptr);
    EXPECT_EQ(entry.get(), results[0].get());
    EXPECT_EQ(entry->size(), 1U);
  }
  PatternCache::GetInstance().Clear();
}

// Patterns() 内部重入另一个缓存 key 时不能被全局锁阻塞。
TEST_F(UtestPatternFusionPass, PatternCache_BuildFnCanReenterDifferentKey) {
  PatternCache::GetInstance().Clear();
  std::atomic<int32_t> inner_build_count{0};
  const auto inner_build_fn = [&inner_build_count]() {
    ++inner_build_count;
    return std::vector<PatternUniqPtr>{};
  };
  const auto outer_build_fn = [&inner_build_fn]() {
    const auto inner = PatternCache::GetInstance().GetOrBuild("P2PatternCacheReenterInner", inner_build_fn);
    EXPECT_NE(inner, nullptr);
    return std::vector<PatternUniqPtr>{};
  };
  const auto outer = PatternCache::GetInstance().GetOrBuild("P2PatternCacheReenterOuter", outer_build_fn);
  EXPECT_NE(outer, nullptr);
  EXPECT_EQ(inner_build_count.load(), 1);
  PatternCache::GetInstance().Clear();
}

// Patterns() 重入同一个缓存 key 时无法等待自己完成构建，应返回空集而不是死锁。
TEST_F(UtestPatternFusionPass, PatternCache_SameKeyReentryReturnsEmptyWithoutDeadlock) {
  PatternCache::GetInstance().Clear();
  std::atomic<int32_t> build_count{0};
  std::function<std::vector<PatternUniqPtr>()> build_fn;
  build_fn = [&build_count, &build_fn]() {
    ++build_count;
    if (build_count.load() == 1) {
      const auto reentrant = PatternCache::GetInstance().GetOrBuild("P2PatternCacheSameReenter", build_fn);
      EXPECT_NE(reentrant, nullptr);
      EXPECT_TRUE(reentrant->empty());
    }
    return std::vector<PatternUniqPtr>{};
  };
  const auto result = PatternCache::GetInstance().GetOrBuild("P2PatternCacheSameReenter", build_fn);
  EXPECT_NE(result, nullptr);
  EXPECT_TRUE(result->empty());
  // 同名重入不会再次调用 build_fn，直接返回空集，避免等待自己。
  EXPECT_EQ(build_count.load(), 1);
  PatternCache::GetInstance().Clear();
}

// 不同 key 的 build_fn 不在全局锁内执行：key A 的构建阻塞时，key B 仍然可以完成。
TEST_F(UtestPatternFusionPass, PatternCache_DifferentKeyBuildDoesNotBlockOnGlobalLock) {
  PatternCache::GetInstance().Clear();
  std::promise<void> build_a_started;
  std::promise<void> release_build_a;
  const auto release_build_a_future = release_build_a.get_future().share();
  const auto build_a = [&build_a_started, &release_build_a_future]() {
    build_a_started.set_value();
    release_build_a_future.wait();
    return std::vector<PatternUniqPtr>{};
  };
  const auto build_b = []() { return std::vector<PatternUniqPtr>{}; };

  auto future_a = std::async(std::launch::async, [&build_a]() {
    return PatternCache::GetInstance().GetOrBuild("P2PatternCacheBlockA", build_a);
  });
  build_a_started.get_future().wait();
  auto future_b = std::async(std::launch::async, [&build_b]() {
    return PatternCache::GetInstance().GetOrBuild("P2PatternCacheBlockB", build_b);
  });

  const auto b_status = future_b.wait_for(std::chrono::seconds(2));
  release_build_a.set_value();
  EXPECT_EQ(b_status, std::future_status::ready);
  EXPECT_EQ(future_a.wait_for(std::chrono::seconds(5)), std::future_status::ready);
  ASSERT_NE(future_b.get(), nullptr);
  ASSERT_NE(future_a.get(), nullptr);
  PatternCache::GetInstance().Clear();
}

// build_fn 抛异常时，同 key 的并发等待方也必须收到异常。
TEST_F(UtestPatternFusionPass, PatternCache_BuildExceptionPropagatesToWaiters) {
  PatternCache::GetInstance().Clear();
  std::atomic<int32_t> build_count{0};
  const auto build_fn = [&build_count]() -> std::vector<PatternUniqPtr> {
    ++build_count;
    throw std::runtime_error("pattern build failed");
  };

  std::atomic<int32_t> caught_count{0};
  std::vector<std::future<void>> waiters;
  for (int32_t i = 0; i < 2; ++i) {
    waiters.emplace_back(std::async(std::launch::async, [&build_fn, &caught_count]() {
      try {
        (void)PatternCache::GetInstance().GetOrBuild("P2PatternCacheExceptionKey", build_fn);
      } catch (const std::runtime_error &) {
        ++caught_count;
      }
    }));
  }
  for (auto &waiter : waiters) {
    waiter.wait();
  }
  EXPECT_EQ(caught_count.load(), 2);
  EXPECT_EQ(build_count.load(), 1);
  PatternCache::GetInstance().Clear();
}

// 构建失败的条目不缓存，下次调用可以重新构建并成功。
TEST_F(UtestPatternFusionPass, PatternCache_FailedBuildCanBeRetried) {
  PatternCache::GetInstance().Clear();
  std::atomic<int32_t> build_count{0};
  std::atomic<bool> throw_now{true};
  const auto build_fn = [&build_count, &throw_now]() -> std::vector<PatternUniqPtr> {
    ++build_count;
    if (throw_now.load()) {
      throw std::runtime_error("pattern build failed");
    }
    return {};
  };

  bool first_build_threw = false;
  try {
    (void)PatternCache::GetInstance().GetOrBuild("P2PatternCacheRetryKey", build_fn);
  } catch (const std::runtime_error &) {
    first_build_threw = true;
  }
  EXPECT_TRUE(first_build_threw);
  EXPECT_EQ(build_count.load(), 1);

  throw_now.store(false);
  const auto retry_result = PatternCache::GetInstance().GetOrBuild("P2PatternCacheRetryKey", build_fn);
  ASSERT_NE(retry_result, nullptr);
  EXPECT_TRUE(retry_result->empty());
  EXPECT_EQ(build_count.load(), 2);
  PatternCache::GetInstance().Clear();
}

// 不同 pass_name 条目互不串扰。
TEST_F(UtestPatternFusionPass, PatternCache_DistinctPassNamesIndependent) {
  PatternCache::GetInstance().Clear();
  CountingTransDataToReluPass pass_a;
  CountingTransDataToReluPass pass_b;
  // 各自独立的目标图，避免相互替换干扰
  auto target_graph_a = BuildTransDataOnlyTargetGraph();
  auto target_graph_b = BuildTransDataOnlyTargetGraph();
  CustomPassContext context_a;
  context_a.SetPassName("P2PatternCacheDistinctA");
  CustomPassContext context_b;
  context_b.SetPassName("P2PatternCacheDistinctB");
  EXPECT_EQ(pass_a.Run(target_graph_a, context_a), SUCCESS);
  EXPECT_EQ(pass_b.Run(target_graph_b, context_b), SUCCESS);
  EXPECT_EQ(pass_a.patterns_build_count, 1);
  EXPECT_EQ(pass_b.patterns_build_count, 1);
  PatternCache::GetInstance().Clear();
}

// 缓存条目被多个编译线程共享：并发 Run 同名 pass（各自独立 pass 实例与目标图）。
// 共享 pattern 图的拓扑排序在写入缓存前完成一次，此后匹配路径只读，各线程结果一致。
TEST_F(UtestPatternFusionPass, PatternCache_SharedPatternConcurrentRunConsistent) {
  PatternCache::GetInstance().Clear();
  constexpr int32_t kThreadNum = 8;
  std::vector<GraphPtr> target_graphs;
  for (int32_t i = 0; i < kThreadNum; ++i) {
    target_graphs.emplace_back(BuildTransDataOnlyTargetGraph());
  }
  std::vector<std::thread> workers;
  std::vector<Status> run_results(kThreadNum, INTERNAL_ERROR);
  std::vector<size_t> relu_counts(kThreadNum, 0U);
  for (int32_t i = 0; i < kThreadNum; ++i) {
    workers.emplace_back([&, i]() {
      CountingTransDataToReluPass concurrent_pass;
      CustomPassContext context;
      context.SetPassName("P2PatternCacheSharedConcurrentPass");
      run_results[i] = concurrent_pass.Run(target_graphs[i], context);
      const auto compute_graph = GraphUtilsEx::GetComputeGraph(*target_graphs[i]);
      for (const auto &node : compute_graph->GetDirectNode()) {
        if (node->GetType() == "Relu") {
          ++relu_counts[i];
        }
      }
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
  for (int32_t i = 0; i < kThreadNum; ++i) {
    EXPECT_EQ(run_results[i], SUCCESS);
    EXPECT_EQ(relu_counts[i], relu_counts[0]);
    EXPECT_GT(relu_counts[i], 0U);
  }
  PatternCache::GetInstance().Clear();
}

// 高线程数压测：16 个线程、每线程 20 次独立目标图 Run，共享同名 pass 的 pattern 缓存。
// 验证高并发度下 Patterns() 仍只构建一次，所有 Run 成功且替换结果与单线程一致。
TEST_F(UtestPatternFusionPass, PatternCache_SharedPatternConcurrentRunStress16Threads) {
  PatternCache::GetInstance().Clear();
  constexpr int32_t kThreadNum = 16;
  constexpr int32_t kIterations = 20;
  std::vector<std::thread> workers;
  std::vector<Status> run_results(kThreadNum, INTERNAL_ERROR);
  std::vector<int32_t> build_counts(kThreadNum, 0);
  std::atomic<bool> start{false};
  for (int32_t i = 0; i < kThreadNum; ++i) {
    workers.emplace_back([&, i]() {
      while (!start.load()) {
        std::this_thread::yield();
      }
      Status local_result = SUCCESS;
      int32_t local_build_count = 0;
      for (int32_t iter = 0; iter < kIterations; ++iter) {
        CountingTransDataToReluPass stress_pass;
        CustomPassContext context;
        context.SetPassName("P2PatternCacheSharedStress16Pass");
        auto target_graph = BuildTransDataOnlyTargetGraph();
        const auto ret = stress_pass.Run(target_graph, context);
        if (ret != SUCCESS) {
          local_result = ret;
        }
        local_build_count += stress_pass.patterns_build_count;
      }
      run_results[i] = local_result;
      build_counts[i] = local_build_count;
    });
  }
  start.store(true);
  for (auto &worker : workers) {
    worker.join();
  }
  int32_t total_build_count = 0;
  for (int32_t i = 0; i < kThreadNum; ++i) {
    EXPECT_EQ(run_results[i], SUCCESS);
    total_build_count += build_counts[i];
  }
  EXPECT_EQ(total_build_count, 1);
  PatternCache::GetInstance().Clear();
}

// 显式传入空 PatternMatcherConfig 时回退默认配置，Run 不应解引用空指针崩溃。
TEST_F(UtestPatternFusionPass, NullConfigFallsBackToDefault) {
  class NullConfigPass : public PatternFusionPass {
   public:
    NullConfigPass() : PatternFusionPass(nullptr) {}

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      return {};
    }
    std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &) override {
      return nullptr;
    }
  };
  NullConfigPass pass;
  auto target_graph = BuildTransDataOnlyTargetGraph();
  CustomPassContext context;
  context.SetPassName("P2NullConfigPass");
  EXPECT_EQ(pass.Run(target_graph, context), NOT_CHANGED);
}

// 用户回调改目标图属契约违反：复用的 boundary 节点集与已跳过的融合属性检查都定格在回调之前，
// 替换会静默继续并产出错图。节点数比对常开，DEBUG 下再额外重跑 IsSupportFuse。
TEST_F(UtestPatternFusionPass, CallbackGuard_DetectsTargetGraphModifiedInReplacement) {
  PatternCache::GetInstance().Clear();
  struct DlogLevelGuard {
    ~DlogLevelGuard() {
      dlog_setlevel(GE_MODULE_NAME, DLOG_ERROR, 0);
    }
  } dlog_level_guard;

  class NodeRemovingReplacementPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      auto pattern_graph = ge::es::EsGraphBuilder("p2_callback_guard_pattern");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
      esb_graph->SetGraphOutput(transdata, 0);
      std::vector<PatternUniqPtr> patterns;
      patterns.emplace_back(std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset())));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &match_result) override {
      // 契约违反：在替换回调里把匹配到的目标图节点移出目标图
      for (const auto &matched_node : match_result->GetMatchedNodes()) {
        const auto node = NodeAdapter::GNode2Node(matched_node);
        const auto owner_graph = node->GetOwnerComputeGraph();
        if ((owner_graph != nullptr) && (node->GetType() == TRANSDATA)) {
          (void)GraphUtils::RemoveNodeWithoutRelink(owner_graph, node);
          break;
        }
      }
      auto replace_graph = ge::es::EsGraphBuilder("p2_callback_guard_replacement");
      auto esb_graph = replace_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      return replace_graph.BuildAndReset();
    }
  };

  // DEBUG 与 release 两种日志级别都要能发现节点数变化；release 下不执行 IsSupportFuse 复查。
  for (const bool debug_enabled : {true, false}) {
    dlog_setlevel(GE_MODULE_NAME, debug_enabled ? DLOG_DEBUG : DLOG_ERROR, debug_enabled ? 1 : 0);
    NodeRemovingReplacementPass removing_pass;
    auto target_graph = BuildTransDataOnlyTargetGraph();
    CustomPassContext context;
    context.SetPassName(debug_enabled ? "P2CallbackGuardDebugPass" : "P2CallbackGuardReleasePass");
    EXPECT_EQ(removing_pass.Run(target_graph, context), FAILED);
  }
  PatternCache::GetInstance().Clear();
}

// 回调重复返回缓存的替换图模板（浅拷贝）时，第二次替换被拒绝，Run 返回失败，目标图保持第一次替换后的状态
TEST_F(UtestPatternFusionPass, ReusedReplacementGraph_RejectedBeforeTargetGraphModified) {
  PatternCache::GetInstance().Clear();

  class CachedTemplateReplacementPass : public PatternFusionPass {
   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      std::vector<PatternUniqPtr> patterns;
      patterns.emplace_back(BuildNamedTransDataPattern("p2_reused_replacement_pattern"));
      return patterns;
    }
    std::unique_ptr<Graph> Replacement(const std::unique_ptr<MatchResult> &match_result) override {
      ++replace_count;
      if (template_ == nullptr) {
        template_ = BuildReluReplacementWithStubInfer();
      }
      // Graph 的拷贝构造与其共享底层 ComputeGraph，等于把同一张替换图再次返回
      return std::unique_ptr<Graph>(new Graph(*template_));
    }

   public:
    int32_t replace_count = 0;
    std::unique_ptr<Graph> template_;
  };

  CachedTemplateReplacementPass cached_template_pass;
  auto target_graph = BuildTransDataChainTargetGraph();
  CustomPassContext context;
  EXPECT_EQ(cached_template_pass.Run(target_graph, context), FAILED);
  EXPECT_EQ(cached_template_pass.replace_count, 2);
  // 目标图保持第一次替换后的状态：链上第一个 TransData 已被替换为 Relu，第二个仍在，节点表中没有重复节点
  const auto target_compute_graph = GraphUtilsEx::GetComputeGraph(*target_graph);
  const auto target_nodes = target_compute_graph->GetDirectNode();
  EXPECT_EQ(std::count_if(target_nodes.begin(), target_nodes.end(),
                          [](const NodePtr &node) { return strcmp(node->GetTypePtr(), TRANSDATA) == 0; }),
            1);
  EXPECT_EQ(std::count_if(target_nodes.begin(), target_nodes.end(),
                          [](const NodePtr &node) { return strcmp(node->GetTypePtr(), "Relu") == 0; }),
            1);
  EXPECT_EQ(std::set<NodePtr>(target_nodes.begin(), target_nodes.end()).size(), target_nodes.size());
  PatternCache::GetInstance().Clear();
}

// 非法模板（NetOutput 输入未连接）不得进入进程缓存：首次构建抛错后，
// 失败占位被移除，后续同名调用可以重新执行 build_fn。
TEST_F(UtestPatternFusionPass, PatternCache_InvalidPatternNotCached) {
  PatternCache::GetInstance().Clear();
  const auto build_invalid = []() -> std::vector<PatternUniqPtr> {
    auto pattern_graph = es::EsGraphBuilder("invalid_pattern_cache");
    auto esb_graph = pattern_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto relu = EsRelu(data);
    esb_graph->SetGraphOutput(relu, 0);
    auto graph = pattern_graph.BuildAndReset();
    const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
    if (pattern_compute_graph == nullptr) {
      return {};
    }
    const auto netoutput = pattern_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
    NodePtr relu_node;
    for (const auto &node : pattern_compute_graph->GetDirectNode()) {
      if (strcmp(node->GetTypePtr(), "Relu") == 0) {
        relu_node = node;
      }
    }
    if ((netoutput == nullptr) || (relu_node == nullptr)) {
      return {};
    }
    (void)GraphUtils::RemoveEdge(relu_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));
    std::vector<PatternUniqPtr> patterns;
    patterns.emplace_back(std::make_unique<Pattern>(std::move(*graph)));
    return patterns;
  };

  EXPECT_THROW((void)PatternCache::GetInstance().GetOrBuild("P2InvalidPatternCache", build_invalid),
               std::runtime_error);

  std::atomic<int32_t> build_count{0};
  const auto build_valid = [&build_count]() {
    ++build_count;
    return std::vector<PatternUniqPtr>{};
  };
  (void)PatternCache::GetInstance().GetOrBuild("P2InvalidPatternCache", build_valid);
  EXPECT_EQ(build_count.load(), 1);
  PatternCache::GetInstance().Clear();
}

// 发布前准备失败（NetOutput 输入未连接）必须由 Run 收敛为失败返回，不能让 PatternCache 的异常
// 冒泡终止进程；失败条目不进缓存，后续同名 Run 会重新执行 Patterns()。
TEST_F(UtestPatternFusionPass, Run_InvalidPatternReturnsFailedAndRetries) {
  class InvalidPatternPass : public PatternFusionPass {
   public:
    explicit InvalidPatternPass(std::atomic<int32_t> &build_count) : build_count_(build_count) {}

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      ++build_count_;
      auto pattern_graph = es::EsGraphBuilder("invalid_pattern_run");
      auto esb_graph = pattern_graph.GetCGraphBuilder();
      auto data = EsCreateGraphInput(esb_graph, 0);
      auto relu = EsRelu(data);
      esb_graph->SetGraphOutput(relu, 0);
      auto graph = pattern_graph.BuildAndReset();
      const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
      if (pattern_compute_graph == nullptr) {
        return {};
      }
      const auto netoutput = pattern_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
      NodePtr relu_node;
      for (const auto &node : pattern_compute_graph->GetDirectNode()) {
        if (strcmp(node->GetTypePtr(), "Relu") == 0) {
          relu_node = node;
        }
      }
      if ((netoutput == nullptr) || (relu_node == nullptr)) {
        return {};
      }
      (void)GraphUtils::RemoveEdge(relu_node->GetOutDataAnchor(0), netoutput->GetInDataAnchor(0));
      std::vector<PatternUniqPtr> patterns;
      patterns.emplace_back(std::make_unique<Pattern>(std::move(*graph)));
      return patterns;
    }

    GraphUniqPtr Replacement(const std::unique_ptr<MatchResult> &) override {
      return nullptr;
    }

   private:
    std::atomic<int32_t> &build_count_;
  };

  PatternCache::GetInstance().Clear();
  std::atomic<int32_t> build_count{0};
  InvalidPatternPass pass(build_count);
  auto target_graph = GraphUtilsEx::CreateGraphPtrFromComputeGraph(gert::ShareGraph::LstmpGraph());
  CustomPassContext context;
  context.SetPassName(AscendString("P2InvalidRunPattern"));

  EXPECT_EQ(pass.Run(target_graph, context), FAILED);
  EXPECT_EQ(pass.Run(target_graph, context), FAILED);
  EXPECT_EQ(build_count.load(), 2);
  PatternCache::GetInstance().Clear();
}
}  // namespace fusion
}  // namespace ge
