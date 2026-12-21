/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstring>
#include <vector>

#include "common/share_graph.h"
#include "es_ge_test_ops.h"
#include "ge/fusion/pass/pattern_fusion_pass.h"
#include "ge/fusion/pattern.h"
#include "ge_graph_dsl/graph_dsl.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"
#include "register/custom_pass_context_impl.h"
#include "stub/gert_runtime_stub.h"

namespace ge {
namespace fusion {
using namespace ge::es;

class UtestPatternFusionPassV2 : public testing::Test {
 public:
  static void SetUpTestSuite() {}
  static void TearDownTestSuite() {}
};

namespace {
// 构造 transdata→relu 的简单 V2 pass，提供两个 hook 的可观测 callback。
// MeetRequirements / Replacement 可被外部 lambda 接管，用来观测入参 pass_context。
class ProbeV2Pass : public PatternFusionPassV2 {
 public:
  using MeetReqProbe = std::function<bool(const std::unique_ptr<MatchResult> &, CustomPassContext &)>;
  using ReplacementProbe = std::function<GraphUniqPtr(const std::unique_ptr<MatchResult> &, CustomPassContext &)>;

  ProbeV2Pass() = default;
  explicit ProbeV2Pass(std::unique_ptr<PatternMatcherConfig> match_config)
      : PatternFusionPassV2(std::move(match_config)) {}

  void SetMeetRequirementsProbe(MeetReqProbe probe) {
    meet_req_probe_ = std::move(probe);
  }
  void SetReplacementProbe(ReplacementProbe probe) {
    replacement_probe_ = std::move(probe);
  }

 protected:
  std::vector<PatternUniqPtr> Patterns() override {
    std::vector<PatternUniqPtr> patterns;
    auto pattern_graph = ge::es::EsGraphBuilder("pattern");
    auto esb_graph = pattern_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto transdata = EsTransData(data, "0", "29", 0, 0, 0);
    esb_graph->SetGraphOutput(transdata, 0);
    patterns.emplace_back(std::make_unique<Pattern>(std::move(*pattern_graph.BuildAndReset())));
    return patterns;
  }

  bool MeetRequirements(const std::unique_ptr<MatchResult> &match_result, CustomPassContext &pass_context) override {
    if (meet_req_probe_) {
      return meet_req_probe_(match_result, pass_context);
    }
    return PatternFusionPassV2::MeetRequirements(match_result, pass_context);
  }

  GraphUniqPtr Replacement(const std::unique_ptr<MatchResult> &match_result, CustomPassContext &pass_context) override {
    if (replacement_probe_) {
      return replacement_probe_(match_result, pass_context);
    }
    return BuildReluReplacement();
  }

 private:
  static GraphUniqPtr BuildReluReplacement() {
    auto replace_graph = ge::es::EsGraphBuilder("replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto relu = EsRelu(data);
    esb_graph->SetGraphOutput(relu, 0);
    return replace_graph.BuildAndReset();
  }

  MeetReqProbe meet_req_probe_;
  ReplacementProbe replacement_probe_;
};

GraphPtr MakeTargetGraph() {
  auto target_compute_graph = gert::ShareGraph::LstmpGraph();
  return GraphUtilsEx::CreateGraphPtrFromComputeGraph(target_compute_graph);
}

// 模板非法（NetOutput 输入未连接）的 V2 pass，用来观测发布前准备失败的收敛行为。
class InvalidPatternV2Pass : public PatternFusionPassV2 {
 public:
  int32_t GetBuildCount() const {
    return build_count_;
  }

 protected:
  std::vector<PatternUniqPtr> Patterns() override {
    ++build_count_;
    auto pattern_graph = ge::es::EsGraphBuilder("invalid_pattern_v2");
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

  GraphUniqPtr Replacement(const std::unique_ptr<MatchResult> &, CustomPassContext &) override {
    return nullptr;
  }

 private:
  int32_t build_count_ = 0;
};
}  // namespace

TEST_F(UtestPatternFusionPassV2, RunSuccess_BasicV2Flow) {
  auto target_graph = MakeTargetGraph();
  ProbeV2Pass pass;
  CustomPassContext context;
  EXPECT_EQ(pass.Run(target_graph, context), SUCCESS);

  // 再跑一次，已无 transdata 可匹配，期望 NOT_CHANGED。
  EXPECT_EQ(pass.Run(target_graph, context), NOT_CHANGED);
}

TEST_F(UtestPatternFusionPassV2, MeetRequirements_ReceivesPassContext) {
  auto target_graph = MakeTargetGraph();
  ProbeV2Pass pass;
  CustomPassContext context;
  context.SetPassName(AscendString("V2_TestPass"));

  bool meet_invoked = false;
  std::string observed_pass_name;
  pass.SetMeetRequirementsProbe([&](const std::unique_ptr<MatchResult> &, CustomPassContext &ctx) {
    meet_invoked = true;
    observed_pass_name = ctx.GetPassName().GetString();
    return true;
  });

  EXPECT_EQ(pass.Run(target_graph, context), SUCCESS);
  EXPECT_TRUE(meet_invoked);
  EXPECT_EQ(observed_pass_name, "V2_TestPass");
}

TEST_F(UtestPatternFusionPassV2, Replacement_ReceivesPassContextAndCanWriteErrorMessage) {
  auto target_graph = MakeTargetGraph();
  ProbeV2Pass pass;
  CustomPassContext context;
  context.SetPassName(AscendString("V2_TestPass"));

  bool replacement_invoked = false;
  std::string observed_pass_name;
  pass.SetReplacementProbe([&](const std::unique_ptr<MatchResult> &, CustomPassContext &ctx) -> GraphUniqPtr {
    replacement_invoked = true;
    observed_pass_name = ctx.GetPassName().GetString();
    ctx.SetErrorMessage(AscendString("v2_replacement_was_here"));
    auto replace_graph = ge::es::EsGraphBuilder("replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto relu = EsRelu(data);
    esb_graph->SetGraphOutput(relu, 0);
    return replace_graph.BuildAndReset();
  });

  EXPECT_EQ(pass.Run(target_graph, context), SUCCESS);
  EXPECT_TRUE(replacement_invoked);
  EXPECT_EQ(observed_pass_name, "V2_TestPass");
  EXPECT_STREQ(context.GetErrorMessage().GetString(), "v2_replacement_was_here");
}

TEST_F(UtestPatternFusionPassV2, MeetRequirements_DefaultReturnsTrueAndReplaces) {
  // 仅设置 ReplacementProbe，不 override MeetRequirements；期望走 PatternFusionPassV2 默认实现（返回 true）。
  auto target_graph = MakeTargetGraph();
  ProbeV2Pass pass;
  CustomPassContext context;

  bool replacement_invoked = false;
  pass.SetReplacementProbe([&](const std::unique_ptr<MatchResult> &, CustomPassContext &) -> GraphUniqPtr {
    replacement_invoked = true;
    auto replace_graph = ge::es::EsGraphBuilder("replacement");
    auto esb_graph = replace_graph.GetCGraphBuilder();
    auto data = EsCreateGraphInput(esb_graph, 0);
    auto relu = EsRelu(data);
    esb_graph->SetGraphOutput(relu, 0);
    return replace_graph.BuildAndReset();
  });

  EXPECT_EQ(pass.Run(target_graph, context), SUCCESS);
  EXPECT_TRUE(replacement_invoked);
}

TEST_F(UtestPatternFusionPassV2, MeetRequirements_FalseSkipsReplacement) {
  auto target_graph = MakeTargetGraph();
  ProbeV2Pass pass;
  CustomPassContext context;

  pass.SetMeetRequirementsProbe([](const std::unique_ptr<MatchResult> &, CustomPassContext &) { return false; });

  bool replacement_invoked = false;
  pass.SetReplacementProbe([&](const std::unique_ptr<MatchResult> &, CustomPassContext &) -> GraphUniqPtr {
    replacement_invoked = true;
    return nullptr;
  });

  EXPECT_EQ(pass.Run(target_graph, context), NOT_CHANGED);
  EXPECT_FALSE(replacement_invoked);
}

TEST_F(UtestPatternFusionPassV2, Replacement_NullptrAborts) {
  auto target_graph = MakeTargetGraph();
  ProbeV2Pass pass;
  CustomPassContext context;

  pass.SetReplacementProbe(
      [](const std::unique_ptr<MatchResult> &, CustomPassContext &) -> GraphUniqPtr { return nullptr; });

  EXPECT_NE(pass.Run(target_graph, context), SUCCESS);
}

// 发布前准备失败（NetOutput 输入未连接）必须由 Run 收敛为失败返回，不能让 PatternCache 的异常
// 冒泡终止进程；失败条目不进缓存，后续同名 Run 会重新执行 Patterns()。
TEST_F(UtestPatternFusionPassV2, Run_InvalidPatternReturnsFailedAndRetries) {
  InvalidPatternV2Pass pass;
  CustomPassContext context;
  context.SetPassName(AscendString("V2_InvalidPatternPass"));
  auto target_graph = MakeTargetGraph();

  EXPECT_EQ(pass.Run(target_graph, context), FAILED);
  EXPECT_EQ(pass.Run(target_graph, context), FAILED);
  EXPECT_EQ(pass.GetBuildCount(), 2);
}

// 开启 IR 属性匹配的 V2 pass 走进程级缓存路径：pattern 侧 IR 定义恢复由缓存按 IsEnableIrAttrMatch()
// 在发布前完成。与 V1 用例 SingleNode_1Input_1Output_EnableIrAttrMatch_NotChange 使用相同的模板与目标图，
// 期望结果一致。
TEST_F(UtestPatternFusionPassV2, Run_EnableIrAttrMatch_NotChangedSameAsV1) {
  ProbeV2Pass pass(PatternMatcherConfigBuilder().EnableIrAttrMatch().Build());
  CustomPassContext context;
  context.SetPassName(AscendString("V2_IrAttrMatchPass"));
  auto target_graph = MakeTargetGraph();

  EXPECT_EQ(pass.Run(target_graph, context), NOT_CHANGED);
}

// 显式传入空 PatternMatcherConfig 时回退默认配置，Run 不应解引用空指针崩溃。
TEST_F(UtestPatternFusionPassV2, NullConfigFallsBackToDefault) {
  class NullConfigV2Pass : public PatternFusionPassV2 {
   public:
    NullConfigV2Pass() : PatternFusionPassV2(nullptr) {}

   protected:
    std::vector<PatternUniqPtr> Patterns() override {
      return {};
    }
    GraphUniqPtr Replacement(const std::unique_ptr<MatchResult> &, CustomPassContext &) override {
      return nullptr;
    }
  };
  NullConfigV2Pass pass;
  auto target_graph = MakeTargetGraph();
  CustomPassContext context;
  context.SetPassName("V2_NullConfigPass");
  EXPECT_EQ(pass.Run(target_graph, context), NOT_CHANGED);
}
}  // namespace fusion
}  // namespace ge
