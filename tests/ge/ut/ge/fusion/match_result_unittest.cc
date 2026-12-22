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
#include <memory>
#include <thread>
#include <vector>
#include "common/share_graph.h"
#include "es_ge_test_ops.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"

#include "ge/fusion/pattern_matcher.h"
#include "ge/fusion/pattern.h"
namespace ge {
namespace fusion {

using namespace es;
class UtestMatchResult : public testing::Test {
 public:
  static void SetUpTestSuite() {}
  static void TearDownTestSuite() {}
};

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
TEST_F(UtestMatchResult, GetCapturedTensor) {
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

  // capture
  pattern->CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(abs1->GetProducer())), 0})
      .CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(exp->GetProducer())), 0});

  auto target_graph = GraphUtilsEx::CreateGraphFromComputeGraph(gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph());
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph));
  std::vector<std::unique_ptr<MatchResult>> match_ret;
  std::unique_ptr<MatchResult> match;
  while ((match = matcher.MatchNext()), match != nullptr) {
    match_ret.emplace_back(std::move(match));
  }
  EXPECT_EQ(match_ret.size(), 1);

  // get captured tensor
  NodeIo asb1_node_output;
  EXPECT_EQ(match_ret[0]->GetCapturedTensor(0, asb1_node_output), SUCCESS);
  NodeIo exp_node_output;
  EXPECT_EQ(match_ret[0]->GetCapturedTensor(1, exp_node_output), SUCCESS);

  AscendString asb1_type;
  asb1_node_output.node.GetType(asb1_type);
  EXPECT_STREQ(asb1_type.GetString(), "Abs");

  AscendString exp_type;
  exp_node_output.node.GetType(exp_type);
  EXPECT_STREQ(exp_type.GetString(), "Exp");

  NodeIo invalie_node_output;
  EXPECT_NE(match_ret[0]->GetCapturedTensor(2, invalie_node_output), SUCCESS);
}

// ==================== 回溯快照拷贝豁免（pattern 侧只读索引共享） ====================
namespace {
std::unique_ptr<Pattern> MakeCapturedPattern() {
  auto pattern_graph = es::EsGraphBuilder("p2_capture_pattern");
  auto esb_graph = pattern_graph.GetCGraphBuilder();
  auto data = EsCreateGraphInput(esb_graph, 0);
  auto abs1 = EsAbs(data);
  auto exp = EsExp(abs1, 0, 0, 0);
  auto relu = EsRelu(abs1);
  esb_graph->SetGraphOutput(exp, 0);
  esb_graph->SetGraphOutput(relu, 1);
  auto graph = pattern_graph.BuildAndReset();
  auto pattern = std::make_unique<Pattern>(std::move(*graph));
  pattern->CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(abs1->GetProducer())), 0})
      .CaptureTensor({NodeAdapter::Node2GNode(NodeAdapter::GNode2Node(exp->GetProducer())), 0});
  return pattern;
}
}  // namespace

// 回溯快照拷贝豁免行为等价：拷贝后的 MatchResult 与原件逐项一致
// （匹配节点对/捕获 tensor/子图边界/匹配节点集合），pattern 侧只读索引经共享引用而非重建。
TEST_F(UtestMatchResult, CopySnapshot_PreservesMatchedResult) {
  auto pattern = MakeCapturedPattern();
  const auto target_graph =
      GraphUtilsEx::CreateGraphFromComputeGraph(gert::ShareGraph::BuildStaticAbsReluExpAddNodeGraph());
  PatternMatcher matcher(std::move(pattern), std::make_shared<Graph>(target_graph));
  auto match = matcher.MatchNext();
  ASSERT_NE(match, nullptr);

  // 拷贝构造（回溯快照路径）
  MatchResult snapshot(*match);

  // 匹配节点对一致
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(match->GetPatternGraph());
  for (const auto &p_node : pattern_compute_graph->GetDirectNode()) {
    GNode matched_by_original;
    GNode matched_by_copy;
    const auto original_status = match->GetMatchedNode(NodeAdapter::Node2GNode(p_node), matched_by_original);
    const auto copy_status = snapshot.GetMatchedNode(NodeAdapter::Node2GNode(p_node), matched_by_copy);
    EXPECT_EQ(original_status, copy_status);
    if (original_status == SUCCESS) {
      AscendString original_name;
      AscendString copy_name;
      matched_by_original.GetName(original_name);
      matched_by_copy.GetName(copy_name);
      EXPECT_STREQ(original_name.GetString(), copy_name.GetString());
    }
  }
  // 捕获 tensor 一致
  for (size_t captured_idx = 0U; captured_idx < 2U; ++captured_idx) {
    NodeIo original_output;
    NodeIo copy_output;
    ASSERT_EQ(match->GetCapturedTensor(captured_idx, original_output), SUCCESS);
    ASSERT_EQ(snapshot.GetCapturedTensor(captured_idx, copy_output), SUCCESS);
    AscendString original_type;
    AscendString copy_type;
    original_output.node.GetType(original_type);
    copy_output.node.GetType(copy_type);
    EXPECT_STREQ(original_type.GetString(), copy_type.GetString());
    EXPECT_EQ(original_output.index, copy_output.index);
  }
  // 匹配节点集合与签名一致
  EXPECT_EQ(snapshot.GetMatchedNodes().size(), match->GetMatchedNodes().size());
  EXPECT_STREQ(snapshot.ToAscendString().GetString(), match->ToAscendString().GetString());
}

// 同一 pattern 上并发构造 MatchResult：并发触发 pattern 侧索引懒构建，构造结果行为一致
TEST_F(UtestMatchResult, PatternSideIndex_ConcurrentBuild) {
  auto pattern = MakeCapturedPattern();
  const Pattern *pattern_raw = pattern.get();
  constexpr int32_t kThreadNum = 8;
  std::vector<std::thread> workers;
  std::vector<std::unique_ptr<MatchResult>> results(kThreadNum);
  for (int32_t i = 0; i < kThreadNum; ++i) {
    workers.emplace_back([pattern_raw, &results, i]() {
      // MatchResult(pattern*) 非拥有构造，仅触发 pattern 侧索引的并发懒建与共享
      results[i] = std::make_unique<MatchResult>(pattern_raw);
    });
  }
  for (auto &worker : workers) {
    worker.join();
  }
  AscendString pattern_name;
  pattern_raw->GetGraph().GetName(pattern_name);
  for (const auto &result : results) {
    ASSERT_NE(result, nullptr);
    AscendString result_pattern_name;
    result->GetPatternGraph().GetName(result_pattern_name);
    EXPECT_STREQ(result_pattern_name.GetString(), pattern_name.GetString());
  }
}
}  // namespace fusion
}  // namespace ge
