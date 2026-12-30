
/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include <regex>
#include <tuple>
#include <utility>
#include "graph/ascendc_ir/ascendc_ir_core/ascendc_ir.h"
#include "graph/attribute_group/attr_group_symbolic_desc.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/debug/ge_op_types.h"
#include "attribute_group/attr_group_shape_env.h"
#include "expression/testcase/source_stub.h"

#include "graph/utils/graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "lowering/asc_lowerer/loop_api.h"
#include "lowering/asc_lowerer/asc_overrides.h"
#include "lowering/lowerings.h"
#include "lowering/op_lowering_impl/lowering_impl.h"
#include "lowering/op_helper/stridedslice.h"
#include "utils/auto_fuse_config.h"
#include "ascgen_log.h"
#include "common/autofuse_platform_api.h"

#include "op_creator_register.h"
#include "all_ops_cpp.h"
#include "esb_graph.h"
#include "compliant_op_desc_builder.h"
#include "scoped_autofuse_test_utils.h"
#include <gtest/gtest.h>

using namespace std;
using namespace testing;

namespace ge {

class LoopNodeLoweringUT : public testing::Test {
 public:
 protected:
  void SetUp() override {
    es_graph_ = std::unique_ptr<es::Graph>(new es::Graph("Hi Lowering graph"));
    RegisterAllOpCreator();
  }
  void TearDown() override {}
  void BuildDynamicRmsNorm() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    gamma.SetSymbolShape({"s1", "s2"});
    auto norm = es::RmsNorm(x, gamma, 0.001F);
    norm.y.SetSymbolShape({"s0", "s1", "s2"});
    norm.rstd.SetSymbolShape({"s0", "1", "1"});
    es_graph_->SetOutput(norm.y, 0);
  }
  void BuildDynamicBatchNorm() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto scale = es_graph_->CreateInput(1, "scale", nullptr);
    auto offset = es_graph_->CreateInput(2, "offset", nullptr);
    auto mean = es_graph_->CreateInput(3, "mean", nullptr);
    auto variance = es_graph_->CreateInput(4, "variance", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2", "s3"});
    for (auto *input : {&scale, &offset, &mean, &variance}) {
      input->SetSymbolShape({"s1"});
    }
    auto norm = es::BatchNorm(x, scale, offset, mean, variance);
    norm.y.SetSymbolShape({"s0", "s1", "s2", "s3"});
    norm.batch_mean.SetSymbolShape({"s1"});
    norm.batch_variance.SetSymbolShape({"s1"});
    norm.reserve_space_1.SetSymbolShape({"s1"});
    norm.reserve_space_2.SetSymbolShape({"s1"});
    norm.reserve_space_3.SetSymbolShape({"1"});
    es_graph_->SetOutput(norm.y, 0);
  }
  static void ExpectDynamicBatchNormInference(const NodePtr &node, const GeTensorDescPtr &x_desc) {
    for (const auto dtype : {DT_FLOAT, DT_FLOAT16, DT_BF16}) {
      x_desc->SetDataType(dtype);
      node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(dtype);
      ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
      auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
      EXPECT_TRUE(kernel.IsSupport());
      EXPECT_FALSE(kernel.IsReduction());
      if (dtype == DT_BF16) {
        EXPECT_NE(kernel.Readable().find(", DT_FLOAT)"), string::npos);
        EXPECT_NE(kernel.Readable().find(", DT_BFLOAT16)"), string::npos);
      }
      EXPECT_NE(kernel.Realize<loop::AscOverrides>("dynamic_batchnorm_inference"), nullptr);
    }
  }
  std::unique_ptr<es::Graph> es_graph_;
};

class ScopedAutofusePlatform {
 public:
  explicit ScopedAutofusePlatform(const std::string &platform) {
    ge::ResetAutofusePlatform();
    status_ = ge::SetAutofusePlatform(platform);
  }
  ~ScopedAutofusePlatform() {
    ge::ResetAutofusePlatform();
  }

  graphStatus Status() const {
    return status_;
  }

 private:
  graphStatus status_ = GRAPH_FAILED;
};

std::vector<std::string> ToExpressionStrings(const std::vector<Expression> &expressions) {
  std::vector<std::string> result;
  result.reserve(expressions.size());
  for (const auto &expression : expressions) {
    result.emplace_back(expression.Str().get());
  }
  return result;
}

void ExpectReshapeAxisChange(loop::KernelBox &kernel, const std::vector<int64_t> &before_axis,
                             const std::vector<std::string> &before_repeats, const std::vector<int64_t> &after_axis,
                             const std::vector<std::string> &after_repeats) {
  const auto &axis_changes = kernel.GetReshapeAxisChanges();
  ASSERT_EQ(axis_changes.size(), 1U);
  EXPECT_EQ(axis_changes[0].before_axis, before_axis);
  EXPECT_EQ(ToExpressionStrings(axis_changes[0].before_repeats), before_repeats);
  EXPECT_EQ(axis_changes[0].after_axis, after_axis);
  EXPECT_EQ(ToExpressionStrings(axis_changes[0].after_repeats), after_repeats);
}

TEST_F(LoopNodeLoweringUT, In2Out1Lowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("Add_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Add(tmp0, tmp1)\n"
            "tmp3 = ops.Store(\"Add_0:0\", tmp2)\n");
}

TEST_F(LoopNodeLoweringUT, MatMulLowering1) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"4", "4", "4"});
    data1.SetSymbolShape({"4", "4", "4"});
    auto mm = es::MatMul(data0, data1);
    mm.SetSymbolShape({"4", "4", "4"});
    es_graph_->SetOutput(mm, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto mm = cg->FindNode("MatMul_0");
  ASSERT_NE(mm, nullptr);
  ge::autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_matmul = true;
  ASSERT_EQ(LoweringManager::Lowering(mm), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(mm->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsCube());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.StoreMatMul(\"MatMul_0:0\", [tmp0, tmp1], transpose_x1=0, transpose_x2=0, offset_x=0, "
            "enable_hf32=1, has_bias=0, has_offset_w=0)\n");
  ge::autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_matmul = false;
}

class MatMulImplModeLoweringUT : public LoopNodeLoweringUT,
                                 public testing::WithParamInterface<std::tuple<std::string, int64_t, int64_t>> {
 protected:
  void SetUp() override {
    LoopNodeLoweringUT::SetUp();
    auto &enabled = ge::autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_matmul;
    previous_enabled_ = enabled;
    enabled = true;
  }
  void TearDown() override {
    ge::autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_matmul = previous_enabled_;
    LoopNodeLoweringUT::TearDown();
  }

 private:
  bool previous_enabled_ = false;
};

TEST_P(MatMulImplModeLoweringUT, PreservesIntegerModeAndGraphAttributes) {
  const ScopedAutofusePlatform platform("3510");
  ASSERT_EQ(platform.Status(), GRAPH_SUCCESS);
  auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
  auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
  data0.SetSymbolShape({"4", "4"});
  data1.SetSymbolShape({"4", "4"});
  auto matmul = es::MatMul(data0, data1);
  matmul.SetSymbolShape({"4", "4"});
  es_graph_->SetOutput(matmul, 0);
  auto graph = es_graph_->Build();
  auto node = GraphUtilsEx::GetComputeGraph(*graph)->FindNode("MatMul_0");
  ASSERT_NE(node, nullptr);
  const auto &[attribute, value, expected] = GetParam();
  if (attribute == "_op_fp32_high_precision") {
    ASSERT_TRUE(AttrUtils::SetBool(node->GetOpDesc(), attribute, value != 0));
  } else {
    ASSERT_TRUE(AttrUtils::SetInt(node->GetOpDesc(), attribute, value));
  }
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
  EXPECT_TRUE(kernel.IsCube());
  EXPECT_NE(kernel.Readable().find("enable_hf32=" + std::to_string(expected) + ","), std::string::npos);
}

INSTANTIATE_TEST_SUITE_P(MatMulModes, MatMulImplModeLoweringUT,
                         testing::Values(std::make_tuple("opImplMode", 0, 0), std::make_tuple("opImplMode", 2, 2),
                                         std::make_tuple("opImplMode", 32, 32), std::make_tuple("opImplMode", 64, 64),
                                         std::make_tuple("_op_impl_mode_enum", 2, 2),
                                         std::make_tuple("_op_impl_mode_enum", 32, 32),
                                         std::make_tuple("_op_impl_mode_enum", 64, 64),
                                         std::make_tuple("_op_fp32_high_precision", 0, 2),
                                         std::make_tuple("_op_fp32_high_precision", 1, 32)));

TEST_F(LoopNodeLoweringUT, In2Out1WithBroadcastCase1Lowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "1"});
    data1.SetSymbolShape({"s0", "s1"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("Add_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d0, 1]->[d0, d1]\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Add(tmp1, tmp2)\n"
            "tmp4 = ops.Store(\"Add_0:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, In2Out1WithBroadcastCase2Lowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"1", "1"});
    data1.SetSymbolShape({"s0", "s1"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("Add_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[1, 1]->[d0, d1]\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Add(tmp1, tmp2)\n"
            "tmp4 = ops.Store(\"Add_0:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, In2Out1WithBroadcastCase3Lowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "1"});
    data1.SetSymbolShape({"1", "s1"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("Add_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d0, 1]->[d0, d1]\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[1, d1]->[d0, d1]\")\n"
            "tmp4 = ops.Add(tmp1, tmp3)\n"
            "tmp5 = ops.Store(\"Add_0:0\", tmp4)\n");
}

TEST_F(LoopNodeLoweringUT, In2Out1WithBroadcastCase4Lowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s1"});
    data1.SetSymbolShape({"s0", "s1"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("Add_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d1]->[d0, d1]\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Add(tmp1, tmp2)\n"
            "tmp4 = ops.Store(\"Add_0:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, In2Out1WithBroadcastCase5Lowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"1"});
    data1.SetSymbolShape({"s0", "s1"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("Add_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[1]->[d0, d1]\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Add(tmp1, tmp2)\n"
            "tmp4 = ops.Store(\"Add_0:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, In1Out1Lowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto exp = es::Exp(data0);
    exp.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(exp, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto exp = cg->FindNode("Exp_0");
  ASSERT_NE(exp, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(exp), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(exp->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Exp(tmp0)\n"
            "tmp2 = ops.Store(\"Exp_0:0\", tmp1)\n");
}

void BuildAdditionalUnaryElementwiseGraph(es::Graph &graph) {
  auto data0 = graph.CreateInput(0, "data0", nullptr);
  data0.SetSymbolShape({"s0", "s1", "s2"});
  auto acosh = es::Acosh(data0);
  acosh.SetSymbolShape({"s0", "s1", "s2"});
  auto asinh = es::Asinh(acosh);
  asinh.SetSymbolShape({"s0", "s1", "s2"});
  auto atan = es::Atan(asinh);
  atan.SetSymbolShape({"s0", "s1", "s2"});
  auto atanh = es::Atanh(atan);
  atanh.SetSymbolShape({"s0", "s1", "s2"});
  auto ceil = es::Ceil(atanh);
  ceil.SetSymbolShape({"s0", "s1", "s2"});
  auto cos = es::Cos(ceil);
  cos.SetSymbolShape({"s0", "s1", "s2"});
  auto cosh = es::Cosh(cos);
  cosh.SetSymbolShape({"s0", "s1", "s2"});
  auto erfc = es::Erfc(cosh);
  erfc.SetSymbolShape({"s0", "s1", "s2"});
  auto expm1 = es::Expm1(erfc);
  expm1.SetSymbolShape({"s0", "s1", "s2"});
  auto floor = es::Floor(expm1);
  floor.SetSymbolShape({"s0", "s1", "s2"});
  auto invert = es::Invert(floor);
  invert.SetSymbolShape({"s0", "s1", "s2"});
  auto lgamma = es::Lgamma(invert);
  lgamma.SetSymbolShape({"s0", "s1", "s2"});
  auto round = es::Round(lgamma);
  round.SetSymbolShape({"s0", "s1", "s2"});
  auto sin = es::Sin(round);
  sin.SetSymbolShape({"s0", "s1", "s2"});
  auto sinh = es::Sinh(sin);
  sinh.SetSymbolShape({"s0", "s1", "s2"});
  auto tan = es::Tan(sinh);
  tan.SetSymbolShape({"s0", "s1", "s2"});
  graph.SetOutput(tan, 0);
}

TEST_F(LoopNodeLoweringUT, AdditionalUnaryElementwiseLowering) {
  ge::ResetAutofusePlatform();
  ASSERT_EQ(ge::SetAutofusePlatform("3510"), GRAPH_SUCCESS);
  std::string platform_name;
  ASSERT_EQ(ge::GetAutofusePlatform(platform_name), GRAPH_SUCCESS);
  ASSERT_EQ(platform_name, "3510");
  BuildAdditionalUnaryElementwiseGraph(*es_graph_);

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  const std::vector<std::pair<std::string, std::string>> lowered_ops = {
      {"Acosh", "Acosh"}, {"Asinh", "Asinh"}, {"Atan", "Atan"},         {"Atanh", "Atanh"},
      {"Ceil", "Ceil"},   {"Cos", "Cos"},     {"Cosh", "Cosh"},         {"Erfc", "Erfc"},
      {"Expm1", "Expm1"}, {"Floor", "Floor"}, {"Invert", "BitwiseNot"}, {"Lgamma", "Lgamma"},
      {"Round", "Round"}, {"Sin", "Sin"},     {"Sinh", "Sinh"},         {"Tan", "Tan"},
  };
  for (const auto &[op_type, loop_op] : lowered_ops) {
    auto node = cg->FindFirstNodeMatchType(op_type);
    ASSERT_NE(node, nullptr) << op_type;
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS) << op_type;
    const auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
    ASSERT_FALSE(kernel.IsExternKernel()) << op_type;
    EXPECT_NE(kernel.Readable().find("ops." + loop_op), std::string::npos) << op_type;
  }
  ge::ResetAutofusePlatform();
}

TEST_F(LoopNodeLoweringUT, AdditionalBinaryElementwiseLowering) {
  ge::ResetAutofusePlatform();
  ASSERT_EQ(ge::SetAutofusePlatform("3510"), GRAPH_SUCCESS);
  std::string platform_name;
  ASSERT_EQ(ge::GetAutofusePlatform(platform_name), GRAPH_SUCCESS);
  ASSERT_EQ(platform_name, "3510");
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto bitwise_or = es::BitwiseOr(data0, data1);
    bitwise_or.SetSymbolShape({"s0", "s1", "s2"});
    auto bitwise_xor = es::BitwiseXor(data0, data1);
    bitwise_xor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(bitwise_or, 0);
    es_graph_->SetOutput(bitwise_xor, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  const std::vector<std::pair<std::string, std::string>> lowered_ops = {{"BitwiseOr", "BitwiseOr"},
                                                                        {"BitwiseXor", "BitwiseXor"}};
  for (const auto &[op_type, loop_op] : lowered_ops) {
    auto node = cg->FindFirstNodeMatchType(op_type);
    ASSERT_NE(node, nullptr) << op_type;
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS) << op_type;
    const auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
    ASSERT_FALSE(kernel.IsExternKernel()) << op_type;
    EXPECT_NE(kernel.Readable().find("ops." + loop_op), std::string::npos) << op_type;
  }
  ge::ResetAutofusePlatform();
}

TEST_F(LoopNodeLoweringUT, PointwiseFusion) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto exp = es::Exp(data0);
    exp.SetSymbolShape({"s0", "s1", "s2"});
    auto abs = es::Abs(exp);
    abs.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(abs, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto exp = cg->FindNode("Exp_0");
  ASSERT_NE(exp, nullptr);
  auto abs = cg->FindNode("Abs_1");
  ASSERT_NE(abs, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  auto kernel_exp = ge::loop::GetKernelBox(exp->GetOutDataAnchor(0));
  ASSERT_TRUE(!kernel_exp.IsExternKernel());
  EXPECT_EQ(kernel_exp.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Exp(tmp0)\n"
            "tmp2 = ops.Store(\"Exp_0:0\", tmp1)\n");

  auto kernel_abs = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_TRUE(!kernel_abs.IsExternKernel());
  EXPECT_EQ(kernel_abs.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Exp(tmp0)\n"
            "tmp2 = ops.Store(\"Exp_0:0\", tmp1)\n"
            "tmp3 = ops.Abs(tmp2)\n"
            "tmp4 = ops.Store(\"Abs_1:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, In1PointwiseFuseion2useOf1) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto exp = es::Exp(data0);
    exp.SetSymbolShape({"s0", "s1", "s2"});
    auto abs1 = es::Abs(exp);
    abs1.SetSymbolShape({"s0", "s1", "s2"});
    auto abs2 = es::Abs(exp);
    abs2.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(abs1, 0);
    es_graph_->SetOutput(abs2, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto exp = cg->FindNode("Exp_0");
  ASSERT_NE(exp, nullptr);
  auto abs1 = cg->FindNode("Abs_1");
  ASSERT_NE(abs1, nullptr);
  auto abs2 = cg->FindNode("Abs_2");
  ASSERT_NE(abs2, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  auto kernel_abs1 = ge::loop::GetKernelBox(abs1->GetOutDataAnchor(0));
  ASSERT_TRUE(!kernel_abs1.IsExternKernel());
  EXPECT_EQ(kernel_abs1.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Exp(tmp0)\n"
            "tmp2 = ops.Store(\"Exp_0:0\", tmp1)\n"
            "tmp3 = ops.Abs(tmp2)\n"
            "tmp4 = ops.Store(\"Abs_1:0\", tmp3)\n");
  auto kernel_abs2 = ge::loop::GetKernelBox(abs2->GetOutDataAnchor(0));
  ASSERT_TRUE(!kernel_abs2.IsExternKernel());
  EXPECT_EQ(kernel_abs2.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Exp(tmp0)\n"
            "tmp2 = ops.Store(\"Exp_0:0\", tmp1)\n"
            "tmp3 = ops.Abs(tmp2)\n"
            "tmp4 = ops.Store(\"Abs_2:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, In2PointwiseFuseion2useOf1) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto data2 = es_graph_->CreateInput(2, "data2", nullptr);
    data2.SetSymbolShape({"s0", "s1", "s2"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1", "s2"});
    auto div = es::Div(add, data2);
    div.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(div, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto div = cg->FindNode("Div_1");
  ASSERT_NE(div, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  auto kernel_div = ge::loop::GetKernelBox(div->GetOutDataAnchor(0));
  ASSERT_TRUE(!kernel_div.IsExternKernel());
  EXPECT_EQ(kernel_div.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Add(tmp0, tmp1)\n"
            "tmp3 = ops.Store(\"Add_0:0\", tmp2)\n"
            "tmp4 = ops.Load(\"data2:0\")\n"
            "tmp5 = ops.Div(tmp3, tmp4)\n"
            "tmp6 = ops.Store(\"Div_1:0\", tmp5)\n");
}

TEST_F(LoopNodeLoweringUT, In1And2PointwiseAnd2use1ComplexLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto data2 = es_graph_->CreateInput(2, "data2", nullptr);
    data2.SetSymbolShape({"s0", "s1", "s2"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"s0", "s1", "s2"});
    auto div = es::Div(add, data2);
    div.SetSymbolShape({"s0", "s1", "s2"});
    auto exp = es::Exp(div);
    exp.SetSymbolShape({"s0", "s1", "s2"});
    auto abs = es::Abs(div);
    abs.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(exp, 0);
    es_graph_->SetOutput(abs, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto exp = cg->FindNode("Exp_2");
  ASSERT_NE(exp, nullptr);
  auto abs = cg->FindNode("Abs_3");
  ASSERT_NE(abs, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  auto kernel_exp = ge::loop::GetKernelBox(exp->GetOutDataAnchor(0));
  ASSERT_TRUE(!kernel_exp.IsExternKernel());
  EXPECT_EQ(kernel_exp.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Add(tmp0, tmp1)\n"
            "tmp3 = ops.Store(\"Add_0:0\", tmp2)\n"
            "tmp4 = ops.Load(\"data2:0\")\n"
            "tmp5 = ops.Div(tmp3, tmp4)\n"
            "tmp6 = ops.Store(\"Div_1:0\", tmp5)\n"
            "tmp7 = ops.Exp(tmp6)\n"
            "tmp8 = ops.Store(\"Exp_2:0\", tmp7)\n");

  auto kernel_abs = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_TRUE(!kernel_abs.IsExternKernel());
  EXPECT_EQ(kernel_abs.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Add(tmp0, tmp1)\n"
            "tmp3 = ops.Store(\"Add_0:0\", tmp2)\n"
            "tmp4 = ops.Load(\"data2:0\")\n"
            "tmp5 = ops.Div(tmp3, tmp4)\n"
            "tmp6 = ops.Store(\"Div_1:0\", tmp5)\n"
            "tmp7 = ops.Abs(tmp6)\n"
            "tmp8 = ops.Store(\"Abs_3:0\", tmp7)\n");
}

template <typename T>
es::Tensor CreateConst(es::Graph &graph, ge::DataType dtype, const std::vector<int64_t> &dims, std::vector<T> value) {
  auto result = es::FileConstant(graph, dims, dtype);
  GeTensorDesc desc(GeShape(dims), ge::FORMAT_ND, dtype);
  GeTensorPtr tensor =
      std::make_shared<GeTensor>(desc, reinterpret_cast<uint8_t *>(value.data()), sizeof(T) * value.size());
  AttrUtils::SetTensor(result.GetEsbTensor()->GetProducer()->GetOpDesc(), "value", tensor);
  result.GetEsbTensor()->GetProducer()->GetOpDesc()->SetType(ge::CONSTANT);
  return result;
}

TEST_F(LoopNodeLoweringUT, LoweringReduceSumInt32) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto axis = CreateConst(*es_graph_, ge::DT_INT32, {1}, std::vector<int32_t>{1});
    auto reduce = es::ReduceSum(data0, axis, false);
    reduce.SetSymbolShape({"s0", "s2"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reduce = cg->FindNode("ReduceSum_1");
  ASSERT_NE(reduce, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }

  auto kernel = ge::loop::GetKernelBox(reduce->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.StoreReduction(\"ReduceSum_1:0\", ops.Sum(tmp0, \"[d0, d1, d2]->[d0, d2]\"))\n");
}

TEST_F(LoopNodeLoweringUT, LoweringReduceSumNegAxis) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto axis = CreateConst(*es_graph_, ge::DT_INT32, {1}, std::vector<int32_t>{-2});
    auto reduce = es::ReduceSum(data0, axis, false);
    reduce.SetSymbolShape({"s0", "s2"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reduce = cg->FindNode("ReduceSum_1");
  ASSERT_NE(reduce, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }

  auto kernel = ge::loop::GetKernelBox(reduce->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.StoreReduction(\"ReduceSum_1:0\", ops.Sum(tmp0, \"[d0, d1, d2]->[d0, d2]\"))\n");
}

TEST_F(LoopNodeLoweringUT, LoweringReduceSumNegAxisOverRank) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto axis = CreateConst(*es_graph_, ge::DT_INT32, {1}, std::vector<int32_t>{-4});
    auto reduce = es::ReduceSum(data0, axis, false);
    reduce.SetSymbolShape({"s0", "s2"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reduce = cg->FindNode("ReduceSum_1");
  ASSERT_NE(reduce, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    LoweringManager::Lowering(node);
  }

  auto kernel = ge::loop::GetKernelBox(reduce->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringReduceSumInt64) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto axis = CreateConst(*es_graph_, ge::DT_INT64, {1}, std::vector<int64_t>{1});
    auto reduce = es::ReduceSum(data0, axis, false);
    reduce.SetSymbolShape({"s0", "s2"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reduce = cg->FindNode("ReduceSum_1");
  ASSERT_NE(reduce, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }

  auto kernel = ge::loop::GetKernelBox(reduce->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.StoreReduction(\"ReduceSum_1:0\", ops.Sum(tmp0, \"[d0, d1, d2]->[d0, d2]\"))\n");
}

TEST_F(LoopNodeLoweringUT, LoweringConcatInt32) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "3"});
    auto concat_dim = CreateConst(*es_graph_, ge::DT_INT32, {1}, std::vector<int32_t>{1});
    auto reduce = es::Concat(concat_dim, {data0, data1}, 2);
    reduce.SetSymbolShape({"s0", "5"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto concat = cg->FindNode("Concat_1");
  ASSERT_NE(concat, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(concat->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.StoreConcat(\"Concat_1:0\", [tmp0, tmp1], concat_dim=1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringConcatInt64) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "3"});
    auto concat_dim = CreateConst(*es_graph_, ge::DT_INT64, {1}, std::vector<int64_t>{1});
    auto reduce = es::Concat(concat_dim, {data0, data1}, 2);
    reduce.SetSymbolShape({"s0", "5"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto concat = cg->FindNode("Concat_1");
  ASSERT_NE(concat, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(concat->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.StoreConcat(\"Concat_1:0\", [tmp0, tmp1], concat_dim=1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringConcatNegAxis) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "3"});
    auto concat_dim = CreateConst(*es_graph_, ge::DT_INT64, {1}, std::vector<int64_t>{-1});
    auto reduce = es::Concat(concat_dim, {data0, data1}, 2);
    reduce.SetSymbolShape({"s0", "5"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto concat = cg->FindNode("Concat_1");
  ASSERT_NE(concat, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(concat->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.StoreConcat(\"Concat_1:0\", [tmp0, tmp1], concat_dim=1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringConcatNegAxisOverRank) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "3"});
    auto concat_dim = CreateConst(*es_graph_, ge::DT_INT64, {1}, std::vector<int64_t>{-3});
    auto reduce = es::Concat(concat_dim, {data0, data1}, 2);
    reduce.SetSymbolShape({"s0", "5"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto concat = cg->FindNode("Concat_1");
  ASSERT_NE(concat, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(concat->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringReduceSumUnsupportedDtype) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto axis = CreateConst(*es_graph_, ge::DT_FLOAT, {1}, std::vector<float>{1});
    auto reduce = es::ReduceSum(data0, axis, false);
    reduce.SetSymbolShape({"s0", "s2"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reduce = cg->FindNode("ReduceSum_1");
  ASSERT_NE(reduce, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    if (node->GetType() == "ReduceSum") {
      ASSERT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    } else {
      ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    }
  }
}

TEST_F(LoopNodeLoweringUT, LoweringReduceSumSupportedMultiAxis) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto axis = CreateConst(*es_graph_, ge::DT_INT32, {2}, std::vector<int32_t>{1, 2});
    auto reduce = es::ReduceSum(data0, axis, false);
    reduce.SetSymbolShape({"s0"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reduce = cg->FindNode("ReduceSum_1");
  ASSERT_NE(reduce, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
}

TEST_F(LoopNodeLoweringUT, LoweringReduceSumUnsupportedAllAxis) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"1", "s1", "s2", "s3"});
    auto axis = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{1, 2, 3});
    auto reduce = es::ReduceSum(data0, axis, true);
    reduce.SetSymbolShape({"1", "1", "1", "1"});
    es_graph_->SetOutput(reduce, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reduce = cg->FindNode("ReduceSum_1");
  ASSERT_NE(reduce, nullptr);

  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(reduce->GetOutDataAnchor(0));
  ASSERT_FALSE(asc_kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, ComplexBiasaddNHWCLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s2"});
    auto add = es::BiasAdd(data0, data1, "NHWC");
    add.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("BiasAdd_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[d2]->[d0, d1, d2]\")\n"
            "tmp3 = ops.Add(tmp0, tmp2)\n"
            "tmp4 = ops.Store(\"BiasAdd_0:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, ComplexBiasaddFailLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s2"});
    auto add = es::BiasAdd(data0, data1, "NHW");
    add.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("BiasAdd_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_FAILED);
}

TEST_F(LoopNodeLoweringUT, ComplexZerosLikeCaseLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s2"});
    auto add = es::BiasAdd(data0, data1, "NHWC");
    add.SetSymbolShape({"s0", "s1", "s2"});
    auto zeros_like = es::ZerosLike(add);
    zeros_like.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(zeros_like, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("ZerosLike_1");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Scalar(\"DT_FLOAT(0)\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Store(\"ZerosLike_1:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringZeroslikeBool) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"28", "28"});
    auto zeroslike = es::ZerosLike(data0);
    zeroslike.SetSymbolShape({"28", "28"});
    es_graph_->SetOutput(zeroslike, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto data0 = cg->FindNode("data0");
  auto data_desc1 = data0->GetOpDesc()->MutableInputDesc(0);
  data_desc1->SetDataType(ge::DT_BOOL);
  data_desc1->SetOriginDataType(ge::DT_BOOL);
  auto data_desc = data0->GetOpDesc()->MutableOutputDesc(0);
  data_desc->SetDataType(ge::DT_BOOL);
  data_desc->SetOriginDataType(ge::DT_BOOL);
  auto tmp = cg->FindNode("ZerosLike_0");
  auto tmp_desc1 = tmp->GetOpDesc()->MutableInputDesc(0);
  tmp_desc1->SetDataType(ge::DT_BOOL);
  tmp_desc1->SetOriginDataType(ge::DT_BOOL);
  auto tmp_desc = tmp->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc->SetDataType(ge::DT_BOOL);
  tmp_desc->SetOriginDataType(ge::DT_BOOL);

  ASSERT_EQ(LoweringManager::Lowering(tmp), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Scalar(\"DT_BOOL(0)\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[]->[d0, d1]\")\n"
            "tmp2 = ops.Store(\"ZerosLike_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, ComplexBiasaddNCHWLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s0"});
    auto abs = es::Abs(data0);
    abs.SetSymbolShape({"s0", "s1", "s2"});
    auto bias_add = es::BiasAdd(abs, data1, "NCHW");
    bias_add.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(bias_add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto bias_add = cg->FindNode("BiasAdd_1");
  ASSERT_NE(bias_add, nullptr);
  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }

  ASSERT_EQ(LoweringManager::Lowering(bias_add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(bias_add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_0:0\", tmp1)\n"
            "tmp3 = ops.Load(\"data1:0\")\n"
            "tmp4 = ops.Broadcast(tmp3, \"[d0]->[d0, d1, d2]\")\n"
            "tmp5 = ops.Add(tmp2, tmp4)\n"
            "tmp6 = ops.Store(\"BiasAdd_1:0\", tmp5)\n");
}

TEST_F(LoopNodeLoweringUT, SelectAndSigmoidLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    auto data2 = es_graph_->CreateInput(2, "data2", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s0", "s1", "s2"});
    data2.SetSymbolShape({"s1", "s2"});
    auto select = es::Select(data0, data1, data2);
    select.SetSymbolShape({"s0", "s1", "s2"});
    auto sigmoid = es::Sigmoid(select);
    sigmoid.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(sigmoid, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto sigmoid = cg->FindNode("Sigmoid_1");
  ASSERT_NE(sigmoid, nullptr);
  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }

  ASSERT_EQ(LoweringManager::Lowering(sigmoid), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(sigmoid->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Load(\"data2:0\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[d1, d2]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Where(tmp0, tmp1, tmp3)\n"
            "tmp5 = ops.Store(\"Select_0:0\", tmp4)\n"
            "tmp6 = ops.Sigmoid(tmp5)\n"
            "tmp7 = ops.Store(\"Sigmoid_1:0\", tmp6)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringAddN) {
  [this]() {
    std::vector<es::Tensor> datas = {};
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"1"});
    datas.emplace_back(data0);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"1", "s1", "s0"});
    datas.emplace_back(data1);
    auto data2 = es_graph_->CreateInput(2, "data2", nullptr);
    data2.SetSymbolShape({"s2", "1", "1"});
    datas.emplace_back(data2);
    auto addN = es::AddN(datas, datas.size());
    addN.SetSymbolShape({"s2", "s1", "s0"});
    es_graph_->SetOutput(addN, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto addN = cg->FindNode("AddN_0");
  ASSERT_NE(addN, nullptr);
  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  auto kernel = ge::loop::GetKernelBox(addN->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsRealizedPersistent());
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[1]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[1, d1, d2]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Add(tmp1, tmp3)\n"
            "tmp5 = ops.Load(\"data2:0\")\n"
            "tmp6 = ops.Broadcast(tmp5, \"[d0, 1, 1]->[d0, d1, d2]\")\n"
            "tmp7 = ops.Add(tmp4, tmp6)\n"
            "tmp8 = ops.Store(\"AddN_0:0\", tmp7)\n");
}

TEST_F(LoopNodeLoweringUT, TileDTensorLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"1", "s1", "s2"});
    auto tile = es::TileD(data0, {5, 1, 1});
    tile.SetSymbolShape({"5", "s1", "s2"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("TileD_0");
  ASSERT_NE(tile, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(tile), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tile->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[1, d1, d2]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Store(\"TileD_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, TileDScalarLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s2"});
    auto tile = es::TileD(data0, {5, 1, 1});
    tile.SetSymbolShape({"5", "1", "s2"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("TileD_0");
  ASSERT_NE(tile, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(tile), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tile->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d2]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Store(\"TileD_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, TileDLoweringFailed) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s2"});
    auto tile = es::TileD(data0, {5, 1, 2});
    tile.SetSymbolShape({"5", "1", "s3"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("TileD_0");
  ASSERT_NE(tile, nullptr);

  ASSERT_NE(LoweringManager::Lowering(tile), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, TileTensorLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"1", "s1", "s2"});
    auto multiplies = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{5, 1, 1});
    auto tile = es::Tile(data0, multiplies);
    tile.SetSymbolShape({"5", "s1", "s2"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("Tile_1");
  ASSERT_NE(tile, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(tile), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tile->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[1, d1, d2]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Store(\"Tile_1:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, TileScalarLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s2"});
    auto multiplies = CreateConst(*es_graph_, ge::DT_INT64, {3}, std::vector<int64_t>{5, 1, 1});
    auto tile = es::Tile(data0, multiplies);
    tile.SetSymbolShape({"5", "1", "s2"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("Tile_1");
  ASSERT_NE(tile, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(tile), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tile->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d2]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Store(\"Tile_1:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, TileLoweringFailed) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s2"});
    auto multiplies = CreateConst(*es_graph_, ge::DT_INT64, {3}, std::vector<int64_t>{5, 1, 2});
    auto tile = es::Tile(data0, multiplies);
    tile.SetSymbolShape({"5", "1", "s3"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("Tile_1");
  ASSERT_NE(tile, nullptr);

  ASSERT_NE(LoweringManager::Lowering(tile), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, TileTensorLoweringConcat) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"2", "s1", "s2"});
    auto multiplies = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{2, 1, 1});
    auto tile = es::Tile(data0, multiplies);
    tile.SetSymbolShape({"4", "s1", "s2"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("Tile_1");
  ASSERT_NE(tile, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(tile), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tile->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.StoreConcat(\"Tile_1:0\", [tmp0, tmp1], concat_dim=0)\n");
}

TEST_F(LoopNodeLoweringUT, SquareLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto square = es::Square(data0);
    square.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(square, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto square = cg->FindNode("Square_0");
  ASSERT_NE(square, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(square), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(square->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.Mul(tmp1, tmp1)\n"
            "tmp3 = ops.Store(\"Square_0:0\", tmp2)\n");
}

TEST_F(LoopNodeLoweringUT, SquaredDifferenceLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto sd = es::SquaredDifference(data0, data1);
    sd.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(sd, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto sd = cg->FindNode("SquaredDifference_0");
  ASSERT_NE(sd, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(sd), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(sd->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Load(\"data1:0\")\n"
            "tmp4 = ops.Sub(tmp1, tmp3)\n"
            "tmp5 = ops.Sub(tmp1, tmp3)\n"
            "tmp6 = ops.Mul(tmp5, tmp5)\n"
            "tmp7 = ops.Store(\"SquaredDifference_0:0\", tmp6)\n");
}

TEST_F(LoopNodeLoweringUT, SquaredDifferenceWithBroadcastLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"s0", "s1", "1"});
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto sd = es::SquaredDifference(data0, data1);
    sd.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(sd, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto sd = cg->FindNode("SquaredDifference_0");
  ASSERT_NE(sd, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(sd), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(sd->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[d0, d1, 1]->[d0, d1, d2]\")\n"
            "tmp3 = ops.Broadcast(tmp1, \"[d0, d1, 1]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Load(\"data1:0\")\n"
            "tmp5 = ops.Load(\"data1:0\")\n"
            "tmp6 = ops.Sub(tmp3, tmp5)\n"
            "tmp7 = ops.Sub(tmp3, tmp5)\n"
            "tmp8 = ops.Mul(tmp7, tmp7)\n"
            "tmp9 = ops.Store(\"SquaredDifference_0:0\", tmp8)\n");
}

TEST_F(LoopNodeLoweringUT, CastLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto cast = es::Cast(data0, DT_INT32);
    cast.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(cast, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto cast = cg->FindNode("Cast_0");
  ASSERT_NE(cast, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(cast), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(cast->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Cast(tmp0, DT_INT32)\n"
            "tmp2 = ops.Store(\"Cast_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, CastLoweringBool) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto cast = es::Cast(data0, DT_BOOL);
    cast.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(cast, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto cast = cg->FindNode("Cast_0");
  ASSERT_NE(cast, nullptr);

  ASSERT_NE(LoweringManager::Lowering(cast), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, SquareSumV1Lowering) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    std::vector<int64_t> axis = {0, -2};
    auto squaresumv1 = es::SquareSumV1(x, axis, true);

    squaresumv1.SetSymbolShape({"1", "1", "s2"});
    es_graph_->SetOutput(squaresumv1, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto squaresumv1 = cg->FindNode("SquareSumV1_0");
  ASSERT_NE(squaresumv1, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(squaresumv1), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(squaresumv1->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Load(\"x:0\")\n"
            "tmp2 = ops.Mul(tmp1, tmp1)\n"
            "tmp3 = ops.StoreReduction(\"SquareSumV1_0:0\", ops.Sum(tmp2, \"[d0, d1, d2]->[1, 1, d2]\"))\n");
}

TEST_F(LoopNodeLoweringUT, SquareSumV1LoweringAllOne) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"1", "1", "s0", "s1", "s2"});
    std::vector<int64_t> axis = {0, 1};
    auto squaresumv1 = es::SquareSumV1(x, axis, true);

    squaresumv1.SetSymbolShape({"1", "1", "s2"});
    es_graph_->SetOutput(squaresumv1, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto squaresumv1 = cg->FindNode("SquareSumV1_0");
  ASSERT_NE(squaresumv1, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(squaresumv1), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(squaresumv1->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Load(\"x:0\")\n"
            "tmp2 = ops.Mul(tmp1, tmp1)\n"
            "tmp3 = ops.Squeeze(tmp2, 0)\n"
            "tmp4 = ops.Squeeze(tmp3, 0)\n"
            "tmp5 = ops.Store(\"SquareSumV1_0:0\", tmp4)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringBiasAddGrad) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1"});
    auto add = es::BiasAddGrad(data0, "NHWC");
    add.SetSymbolShape({"s2"});
    es_graph_->SetOutput(add, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add = cg->FindNode("BiasAddGrad_0");
  ASSERT_NE(add, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(add), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.StoreReduction(\"BiasAddGrad_0:0\", ops.Sum(tmp0, \"[d0, d1]->[d1]\"))\n");
}

TEST_F(LoopNodeLoweringUT, LoweringBroadcastTo) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1"});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"3"});
    auto broadcastto = es::BroadcastTo(x, shape);
    broadcastto.SetSymbolShape({"s2", "s0", "s1"});
    es_graph_->SetOutput(broadcastto, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto broadcastto = cg->FindNode("BroadcastTo_0");
  ASSERT_NE(broadcastto, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(broadcastto->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d1, d2]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Store(\"BroadcastTo_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringLayerNormStaticYOnly) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(2, "beta", nullptr);
    x.SetSymbolShape({"2", "3", "4"});
    gamma.SetSymbolShape({"3", "4"});
    beta.SetSymbolShape({"3", "4"});
    auto layer_norm = es::LayerNorm(x, gamma, beta, -2, -2, 0.001F);
    layer_norm.y.SetSymbolShape({"2", "3", "4"});
    layer_norm.mean.SetSymbolShape({"2", "1", "1"});
    layer_norm.variance.SetSymbolShape({"2", "1", "1"});
    es_graph_->SetOutput(layer_norm.y, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto layer_norm = cg->FindNode("LayerNorm_0");
  ASSERT_NE(layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto y_kernel = loop::GetKernelBox(layer_norm->GetOutDataAnchor(0));
  ASSERT_FALSE(y_kernel.IsExternKernel());
  EXPECT_TRUE(y_kernel.IsReduction());
  const auto readable = y_kernel.Readable();
  EXPECT_EQ(readable.find("ops.Mean"), string::npos);
  EXPECT_NE(readable.find("dims=[1, 2]"), string::npos);
  EXPECT_NE(readable.find("ops.LayerNormSum"), string::npos);
  EXPECT_NE(readable.find("0.08333333581686019897"), string::npos);
  EXPECT_NE(readable.find("ops.Ln"), string::npos);
  EXPECT_NE(readable.find("ops.Exp"), string::npos);
  EXPECT_EQ(readable.find("ops.Rsqrt"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"gamma:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"beta:0\")"), string::npos);

  EXPECT_FALSE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(1)).IsExternKernel());
  EXPECT_FALSE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(2)).IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringLayerNormV3StaticYOnly) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(2, "beta", nullptr);
    x.SetSymbolShape({"2", "3", "4"});
    gamma.SetSymbolShape({"3", "4"});
    beta.SetSymbolShape({"3", "4"});
    auto layer_norm = es::LayerNormV3(x, gamma, beta, -2, -2, 0.001F);
    layer_norm.y.SetSymbolShape({"2", "3", "4"});
    layer_norm.mean.SetSymbolShape({"2", "1", "1"});
    layer_norm.rstd.SetSymbolShape({"2", "1", "1"});
    es_graph_->SetOutput(layer_norm.y, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto layer_norm = cg->FindNode("LayerNormV3_0");
  ASSERT_NE(layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto y_kernel = loop::GetKernelBox(layer_norm->GetOutDataAnchor(0));
  ASSERT_FALSE(y_kernel.IsExternKernel());
  EXPECT_TRUE(y_kernel.IsReduction());
  const auto readable = y_kernel.Readable();
  EXPECT_EQ(readable.find("ops.Mean"), string::npos);
  EXPECT_NE(readable.find("ops.LayerNormSum"), string::npos);
  EXPECT_NE(readable.find("ops.Ln"), string::npos);
  EXPECT_NE(readable.find("ops.Exp"), string::npos);
  EXPECT_EQ(readable.find("ops.Rsqrt"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"gamma:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"beta:0\")"), string::npos);

  EXPECT_FALSE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(1)).IsExternKernel());
  EXPECT_FALSE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(2)).IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringLayerNormWithStatisticsConsumerFallback) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(2, "beta", nullptr);
    x.SetSymbolShape({"2", "3", "4"});
    gamma.SetSymbolShape({"3", "4"});
    beta.SetSymbolShape({"3", "4"});
    auto layer_norm = es::LayerNorm(x, gamma, beta, 1, 1, 0.001F);
    layer_norm.y.SetSymbolShape({"2", "3", "4"});
    layer_norm.mean.SetSymbolShape({"2", "1", "1"});
    layer_norm.variance.SetSymbolShape({"2", "1", "1"});
    auto abs = es::Abs(layer_norm.mean);
    abs.SetSymbolShape({"2", "1", "1"});
    es_graph_->SetOutput(layer_norm.y, 0);
    es_graph_->SetOutput(abs, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto layer_norm = cg->FindNode("LayerNorm_0");
  ASSERT_NE(layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(0)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(1)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(2)).IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringLayerNormV3WithRstdConsumerFallback) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(2, "beta", nullptr);
    x.SetSymbolShape({"2", "3", "4"});
    gamma.SetSymbolShape({"3", "4"});
    beta.SetSymbolShape({"3", "4"});
    auto layer_norm = es::LayerNormV3(x, gamma, beta, 1, 1, 0.001F);
    layer_norm.y.SetSymbolShape({"2", "3", "4"});
    layer_norm.mean.SetSymbolShape({"2", "1", "1"});
    layer_norm.rstd.SetSymbolShape({"2", "1", "1"});
    auto abs = es::Abs(layer_norm.rstd);
    abs.SetSymbolShape({"2", "1", "1"});
    es_graph_->SetOutput(layer_norm.y, 0);
    es_graph_->SetOutput(abs, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto layer_norm = cg->FindNode("LayerNormV3_0");
  ASSERT_NE(layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(0)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(1)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(2)).IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringLayerNormDynamicShapeFallback) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(2, "beta", nullptr);
    x.SetSymbolShape({"s0", "3", "4"});
    gamma.SetSymbolShape({"3", "4"});
    beta.SetSymbolShape({"3", "4"});
    auto layer_norm = es::LayerNorm(x, gamma, beta, 1, 1, 0.001F);
    layer_norm.y.SetSymbolShape({"s0", "3", "4"});
    layer_norm.mean.SetSymbolShape({"s0", "1", "1"});
    layer_norm.variance.SetSymbolShape({"s0", "1", "1"});
    es_graph_->SetOutput(layer_norm.y, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto layer_norm = cg->FindNode("LayerNorm_0");
  ASSERT_NE(layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(0)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(1)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(layer_norm->GetOutDataAnchor(2)).IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringAddLayerNormStaticYOnly) {
  [this]() {
    auto x1 = es_graph_->CreateInput(0, "x1", nullptr);
    auto x2 = es_graph_->CreateInput(1, "x2", nullptr);
    auto gamma = es_graph_->CreateInput(2, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(3, "beta", nullptr);
    auto bias = es_graph_->CreateInput(4, "bias", nullptr);
    x1.SetSymbolShape({"2", "3", "4"});
    x2.SetSymbolShape({"2", "3", "4"});
    gamma.SetSymbolShape({"4"});
    beta.SetSymbolShape({"4"});
    bias.SetSymbolShape({"4"});
    auto add_layer_norm = es::AddLayerNorm(x1, x2, gamma, beta, bias, 0.001F, false);
    add_layer_norm.y.SetSymbolShape({"2", "3", "4"});
    add_layer_norm.mean.SetSymbolShape({"2", "3", "1"});
    add_layer_norm.rstd.SetSymbolShape({"2", "3", "1"});
    add_layer_norm.x.SetSymbolShape({"2", "3", "4"});
    es_graph_->SetOutput(add_layer_norm.y, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add_layer_norm = cg->FindNode("AddLayerNorm_0");
  ASSERT_NE(add_layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto y_kernel = loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(0));
  ASSERT_FALSE(y_kernel.IsExternKernel());
  EXPECT_TRUE(y_kernel.IsReduction());
  const auto readable = y_kernel.Readable();
  EXPECT_NE(readable.find("ops.Load(\"x1:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"x2:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"bias:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Mean"), string::npos);
  EXPECT_NE(readable.find("ops.Rsqrt"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"gamma:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"beta:0\")"), string::npos);

  EXPECT_FALSE(loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(1)).IsExternKernel());
  EXPECT_FALSE(loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(2)).IsExternKernel());
  EXPECT_FALSE(loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(3)).IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringAddLayerNormWithoutBias) {
  [this]() {
    auto x1 = es_graph_->CreateInput(0, "x1", nullptr);
    auto x2 = es_graph_->CreateInput(1, "x2", nullptr);
    auto gamma = es_graph_->CreateInput(2, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(3, "beta", nullptr);
    x1.SetSymbolShape({"2", "3", "4"});
    x2.SetSymbolShape({"2", "3", "4"});
    gamma.SetSymbolShape({"4"});
    beta.SetSymbolShape({"4"});
    auto add_layer_norm = es::AddLayerNorm(x1, x2, gamma, beta, nullptr, 0.001F, false);
    add_layer_norm.y.SetSymbolShape({"2", "3", "4"});
    add_layer_norm.mean.SetSymbolShape({"2", "3", "1"});
    add_layer_norm.rstd.SetSymbolShape({"2", "3", "1"});
    add_layer_norm.x.SetSymbolShape({"2", "3", "4"});
    es_graph_->SetOutput(add_layer_norm.y, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add_layer_norm = cg->FindNode("AddLayerNorm_0");
  ASSERT_NE(add_layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto y_kernel = loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(0));
  ASSERT_FALSE(y_kernel.IsExternKernel());
  const auto readable = y_kernel.Readable();
  EXPECT_NE(readable.find("ops.Load(\"x1:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Load(\"x2:0\")"), string::npos);
  EXPECT_EQ(readable.find("ops.Load(\"bias:0\")"), string::npos);
  EXPECT_NE(readable.find("ops.Mean"), string::npos);
}

TEST_F(LoopNodeLoweringUT, LoweringAddLayerNormWithXConsumerFallback) {
  [this]() {
    auto x1 = es_graph_->CreateInput(0, "x1", nullptr);
    auto x2 = es_graph_->CreateInput(1, "x2", nullptr);
    auto gamma = es_graph_->CreateInput(2, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(3, "beta", nullptr);
    x1.SetSymbolShape({"2", "3", "4"});
    x2.SetSymbolShape({"2", "3", "4"});
    gamma.SetSymbolShape({"4"});
    beta.SetSymbolShape({"4"});
    auto add_layer_norm = es::AddLayerNorm(x1, x2, gamma, beta, nullptr, 0.001F, false);
    add_layer_norm.y.SetSymbolShape({"2", "3", "4"});
    add_layer_norm.mean.SetSymbolShape({"2", "3", "1"});
    add_layer_norm.rstd.SetSymbolShape({"2", "3", "1"});
    add_layer_norm.x.SetSymbolShape({"2", "3", "4"});
    auto abs = es::Abs(add_layer_norm.x);
    abs.SetSymbolShape({"2", "3", "4"});
    es_graph_->SetOutput(add_layer_norm.y, 0);
    es_graph_->SetOutput(abs, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto add_layer_norm = cg->FindNode("AddLayerNorm_0");
  ASSERT_NE(add_layer_norm, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  EXPECT_TRUE(loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(0)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(1)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(2)).IsExternKernel());
  EXPECT_TRUE(loop::GetKernelBox(add_layer_norm->GetOutDataAnchor(3)).IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringLayerNormBetaGammaBackpropV2Neg) {
  [this]() {
    auto dy = es_graph_->CreateInput(0, "dy", nullptr);
    dy.SetSymbolShape({"s0", "s1", "s2"});
    auto res_for_gamma = es_graph_->CreateInput(1, "res_for_gamma", nullptr);
    res_for_gamma.SetSymbolShape({"s0", "s1", "s2"});
    vector<int64_t> shape_gamma = {-1, 0, -1};
    auto tmp = es::LayerNormBetaGammaBackpropV2(dy, res_for_gamma, shape_gamma);
    tmp.pd_gamma.SetSymbolShape({"s1"});
    tmp.pd_beta.SetSymbolShape({"s1"});
    es_graph_->SetOutput(tmp.pd_gamma, 0);
    es_graph_->SetOutput(tmp.pd_beta, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tmp = cg->FindNode("LayerNormBetaGammaBackpropV2_0");
  ASSERT_NE(tmp, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"dy:0\")\n"
            "tmp1 = ops.Load(\"res_for_gamma:0\")\n"
            "tmp2 = ops.Mul(tmp0, tmp1)\n"
            "tmp3 = ops.StoreReduction(\"LayerNormBetaGammaBackpropV2_0:0\", ops.Sum(tmp2, \"[d0, d1, d2]->[d1]\"))\n");

  auto kernel1 = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(1));
  ASSERT_FALSE(kernel1.IsExternKernel());
  EXPECT_EQ(kernel1.Readable(),
            "tmp0 = ops.Load(\"dy:0\")\n"
            "tmp1 = ops.StoreReduction(\"LayerNormBetaGammaBackpropV2_0:1\", ops.Sum(tmp0, \"[d0, d1, d2]->[d1]\"))\n");
}

TEST_F(LoopNodeLoweringUT, LoweringLayerNormBetaGammaBackpropV2) {
  [this]() {
    auto dy = es_graph_->CreateInput(0, "dy", nullptr);
    dy.SetSymbolShape({"s0", "s1", "s2"});
    auto res_for_gamma = es_graph_->CreateInput(1, "res_for_gamma", nullptr);
    res_for_gamma.SetSymbolShape({"s0", "s1", "s2"});
    vector<int64_t> shape_gamma = {2, 2};
    auto tmp = es::LayerNormBetaGammaBackpropV2(dy, res_for_gamma, shape_gamma);
    tmp.pd_gamma.SetSymbolShape({"s2"});
    tmp.pd_beta.SetSymbolShape({"s2"});
    es_graph_->SetOutput(tmp.pd_gamma, 0);
    es_graph_->SetOutput(tmp.pd_beta, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tmp = cg->FindNode("LayerNormBetaGammaBackpropV2_0");
  ASSERT_NE(tmp, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"dy:0\")\n"
            "tmp1 = ops.Load(\"res_for_gamma:0\")\n"
            "tmp2 = ops.Mul(tmp0, tmp1)\n"
            "tmp3 = ops.StoreReduction(\"LayerNormBetaGammaBackpropV2_0:0\", ops.Sum(tmp2, \"[d0, d1, d2]->[d2]\"))\n");

  auto kernel1 = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(1));
  ASSERT_FALSE(kernel1.IsExternKernel());
  EXPECT_EQ(kernel1.Readable(),
            "tmp0 = ops.Load(\"dy:0\")\n"
            "tmp1 = ops.StoreReduction(\"LayerNormBetaGammaBackpropV2_0:1\", ops.Sum(tmp0, \"[d0, d1, d2]->[d2]\"))\n");
}

TEST_F(LoopNodeLoweringUT, LoweringReluGrad) {
  [this]() {
    auto gradients = es_graph_->CreateInput(0, "gradients", nullptr);
    gradients.SetSymbolShape({"s0", "s1", "s2"});
    auto features = es_graph_->CreateInput(1, "features", nullptr);
    features.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::ReluGrad(gradients, features);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("ReluGrad_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"gradients:0\")\n"
            "tmp1 = ops.Load(\"features:0\")\n"
            "tmp2 = ops.Load(\"features:0\")\n"
            "tmp3 = ops.Scalar(\"DT_FLOAT(0.00000000000000000000000000000000000001175494350822)\")\n"
            "tmp4 = ops.Scalar(\"DT_FLOAT(274877906944.000)\")\n"
            "tmp5 = ops.Scalar(\"DT_FLOAT(17592186044416.000)\")\n"
            "tmp6 = ops.Scalar(\"DT_FLOAT(17592186044416.000)\")\n"
            "tmp7 = ops.Broadcast(tmp3, \"[]->[d0, d1, d2]\")\n"
            "tmp8 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp9 = ops.Broadcast(tmp6, \"[]->[d0, d1, d2]\")\n"
            "tmp10 = ops.Broadcast(tmp6, \"[]->[d0, d1, d2]\")\n"
            "tmp11 = ops.Scalar(\"DT_FLOAT(0)\")\n"
            "tmp12 = ops.Scalar(\"DT_FLOAT(0)\")\n"
            "tmp13 = ops.Broadcast(tmp12, \"[]->[d0, d1, d2]\")\n"
            "tmp14 = ops.Broadcast(tmp12, \"[]->[d0, d1, d2]\")\n"
            "tmp15 = ops.IsNan(tmp2)\n"
            "tmp16 = ops.Where(tmp15, tmp14, tmp2)\n"
            "tmp17 = ops.Minimum(tmp16, tmp7)\n"
            "tmp18 = ops.Maximum(tmp17, tmp14)\n"
            "tmp19 = ops.Mul(tmp18, tmp8)\n"
            "tmp20 = ops.Mul(tmp19, tmp10)\n"
            "tmp21 = ops.Mul(tmp20, tmp10)\n"
            "tmp22 = ops.Mul(tmp0, tmp21)\n"
            "tmp23 = ops.Store(\"ReluGrad_0:0\", tmp22)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringReluGradINT32) {
  [this]() {
    auto gradients = es_graph_->CreateInput(0, "gradients", nullptr);
    gradients.SetSymbolShape({"s0", "s1", "s2"});
    auto features = es_graph_->CreateInput(1, "features", nullptr);
    features.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::ReluGrad(gradients, features);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("ReluGrad_0");
  ASSERT_NE(node, nullptr);

  auto nodeptr1 = cg->FindNode("gradients");
  auto tmp_desc = nodeptr1->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc->SetDataType(DT_INT32);
  tmp_desc->SetOriginDataType(DT_INT32);
  auto nodeptr2 = cg->FindNode("features");
  auto tmp_desc2 = nodeptr2->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc2->SetDataType(DT_INT32);
  tmp_desc2->SetOriginDataType(DT_INT32);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"gradients:0\")\n"
            "tmp1 = ops.Load(\"features:0\")\n"
            "tmp2 = ops.Scalar(\"DT_INT32(1)\")\n"
            "tmp3 = ops.Scalar(\"DT_INT32(1)\")\n"
            "tmp4 = ops.Scalar(\"DT_INT32(1)\")\n"
            "tmp5 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp6 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp7 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp8 = ops.Scalar(\"DT_INT32(0)\")\n"
            "tmp9 = ops.Broadcast(tmp8, \"[]->[d0, d1, d2]\")\n"
            "tmp10 = ops.Minimum(tmp1, tmp5)\n"
            "tmp11 = ops.Maximum(tmp10, tmp9)\n"
            "tmp12 = ops.Mul(tmp11, tmp6)\n"
            "tmp13 = ops.Mul(tmp12, tmp7)\n"
            "tmp14 = ops.Mul(tmp0, tmp13)\n"
            "tmp15 = ops.Store(\"ReluGrad_0:0\", tmp14)\n");
}

// TEST_F(LoopNodeLoweringUT, LoweringReluGradINT64) {
//   [this]() {
//     auto gradients = es_graph_->CreateInput(0, "gradients", nullptr);
//     gradients.SetSymbolShape({"s0", "s1", "s2"});
//     auto features = es_graph_->CreateInput(1, "features", nullptr);
//     features.SetSymbolShape({"s0", "s1", "s2"});
//     auto tensor = es::ReluGrad(gradients, features);
//     tensor.SetSymbolShape({"s0", "s1", "s2"});
//     es_graph_->SetOutput(tensor, 0);
//   }();
//
//   auto graph = es_graph_->Build();
//   auto cg = GraphUtilsEx::GetComputeGraph(*graph);
//   auto node = cg->FindNode("ReluGrad_0");
//   ASSERT_NE(node, nullptr);
//
//   auto nodeptr1 = cg->FindNode("gradients");
//   auto tmp_desc = nodeptr1->GetOpDesc()->MutableOutputDesc(0);
//   tmp_desc->SetDataType(DT_INT64);
//   tmp_desc->SetOriginDataType(DT_INT64);
//   auto nodeptr2 = cg->FindNode("features");
//   auto tmp_desc2 = nodeptr2->GetOpDesc()->MutableOutputDesc(0);
//   tmp_desc2->SetDataType(DT_INT64);
//   tmp_desc2->SetOriginDataType(DT_INT64);
//
//   ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
//   auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
//   ASSERT_FALSE(kernel.IsExternKernel());
//   EXPECT_EQ(kernel.Readable(), "tmp0 = ops.Load(\"gradients:0\")\n"
//"tmp1 = ops.Load(\"features:0\")\n"
//"tmp2 = ops.Scalar(\"DT_INT64(0)\")\n"
//"tmp3 = ops.Scalar(\"DT_INT64(0)\")\n"
//"tmp4 = ops.Broadcast(tmp3, \"[]->[d0, d1, d2]\")\n"
//"tmp5 = ops.Broadcast(tmp3, \"[]->[d0, d1, d2]\")\n"
//"tmp6 = ops.Le(tmp1, tmp5)\n"
//"tmp7 = ops.Where(tmp6, tmp5, tmp0)\n"
//"tmp8 = ops.Store(\"ReluGrad_0:0\", tmp7)\n");
// }

TEST_F(LoopNodeLoweringUT, LoweringReluGradUINT8) {
  [this]() {
    auto gradients = es_graph_->CreateInput(0, "gradients", nullptr);
    gradients.SetSymbolShape({"s0", "s1", "s2"});
    auto features = es_graph_->CreateInput(1, "features", nullptr);
    features.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::ReluGrad(gradients, features);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("ReluGrad_0");
  ASSERT_NE(node, nullptr);

  auto nodeptr1 = cg->FindNode("gradients");
  auto tmp_desc = nodeptr1->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc->SetDataType(DT_UINT8);
  tmp_desc->SetOriginDataType(DT_UINT8);
  auto nodeptr2 = cg->FindNode("features");
  auto tmp_desc2 = nodeptr2->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc2->SetDataType(DT_UINT8);
  tmp_desc2->SetOriginDataType(DT_UINT8);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringReluGradBF16) {
  [this]() {
    auto gradients = es_graph_->CreateInput(0, "gradients", nullptr);
    gradients.SetSymbolShape({"s0", "s1", "s2"});
    auto features = es_graph_->CreateInput(1, "features", nullptr);
    features.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::ReluGrad(gradients, features);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("ReluGrad_0");
  ASSERT_NE(node, nullptr);

  auto nodeptr1 = cg->FindNode("gradients");
  auto tmp_desc = nodeptr1->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc->SetDataType(DT_BF16);
  tmp_desc->SetOriginDataType(DT_BF16);
  auto nodeptr2 = cg->FindNode("features");
  auto tmp_desc2 = nodeptr2->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc2->SetDataType(DT_BF16);
  tmp_desc2->SetOriginDataType(DT_BF16);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringRsqrtGrad) {
  [this]() {
    auto y = es_graph_->CreateInput(0, "y", nullptr);
    y.SetSymbolShape({"s0", "s1", "s2"});
    auto dy = es_graph_->CreateInput(1, "dy", nullptr);
    dy.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::RsqrtGrad(y, dy);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("RsqrtGrad_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"y:0\")\n"
            "tmp1 = ops.Load(\"y:0\")\n"
            "tmp2 = ops.Load(\"y:0\")\n"
            "tmp3 = ops.Load(\"dy:0\")\n"
            "tmp4 = ops.Scalar(\"DT_FLOAT(-0.5)\")\n"
            "tmp5 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp6 = ops.Mul(tmp2, tmp2)\n"
            "tmp7 = ops.Mul(tmp2, tmp6)\n"
            "tmp8 = ops.Mul(tmp3, tmp7)\n"
            "tmp9 = ops.Mul(tmp5, tmp8)\n"
            "tmp10 = ops.Store(\"RsqrtGrad_0:0\", tmp9)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringMuls) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::Muls(x, 1.5);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("Muls_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Scalar(\"DT_FLOAT(1.5000000)\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[]->[d0, d1, d2]\")\n"
            "tmp3 = ops.Mul(tmp0, tmp2)\n"
            "tmp4 = ops.Store(\"Muls_0:0\", tmp3)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringAxpy) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::Axpy(x, x, 0.8);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("Axpy_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Load(\"x:0\")\n"
            "tmp2 = ops.Axpy(tmp0, tmp1, 0.8)\n"
            "tmp3 = ops.Store(\"Axpy_0:0\", tmp2)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringSigmoidGrad) {
  [this]() {
    auto y = es_graph_->CreateInput(0, "y", nullptr);
    y.SetSymbolShape({"s0", "s1", "s2"});
    auto dy = es_graph_->CreateInput(1, "dy", nullptr);
    dy.SetSymbolShape({"s0", "s1", "s2"});
    auto tensor = es::SigmoidGrad(y, dy);
    tensor.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tensor, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("SigmoidGrad_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"y:0\")\n"
            "tmp1 = ops.Scalar(\"DT_FLOAT(1)\")\n"
            "tmp2 = ops.Sub(tmp1, tmp0)\n"
            "tmp3 = ops.Load(\"y:0\")\n"
            "tmp4 = ops.Mul(tmp3, tmp2)\n"
            "tmp5 = ops.Load(\"dy:0\")\n"
            "tmp6 = ops.Mul(tmp4, tmp5)\n"
            "tmp7 = ops.Store(\"SigmoidGrad_0:0\", tmp6)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringFill) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "s1"});
    auto tmp = es::Fill(data0, data1);
    tmp.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tmp, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tmp = cg->FindNode("Fill_0");
  ASSERT_NE(tmp, nullptr);
  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsRealizedPersistent());
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data1:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d1, d2]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Store(\"Fill_0:0\", tmp1)\n");
}
TEST_F(LoopNodeLoweringUT, LoweringAddV2) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto tmp = es::AddV2(data0, data1);
    tmp.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(tmp, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tmp = cg->FindNode("AddV2_0");
  ASSERT_NE(tmp, nullptr);
  for (auto &node : cg->GetAllNodes()) {
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  }
  auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Add(tmp0, tmp1)\n"
            "tmp3 = ops.Store(\"AddV2_0:0\", tmp2)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringUnsqueeze) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto unsqueeze = es::Unsqueeze(data0, {0, 1});
    unsqueeze.SetSymbolShape({"1", "1", "s0", "2"});
    es_graph_->SetOutput(unsqueeze, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto unsqueeze = cg->FindFirstNodeMatchType("Unsqueeze");
  ASSERT_NE(unsqueeze, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(unsqueeze->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 0)\n"
            "tmp2 = ops.Unsqueeze(tmp1, 1)\n"
            "tmp3 = ops.StoreReshape(\"Unsqueeze_0:0\", tmp2)\n");
  ExpectReshapeAxisChange(kernel, {0, 1}, {"s0", "2"}, {0, 1, 2, 3}, {"1", "1", "s0", "2"});
}

TEST_F(LoopNodeLoweringUT, LoweringSqueeze) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "1", "2", "1", "1"});
    auto squeeze = es::Squeeze(data0, {1, 3, -1});
    squeeze.SetSymbolShape({"s0", "2"});
    es_graph_->SetOutput(squeeze, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto squeeze = cg->FindFirstNodeMatchType("Squeeze");
  ASSERT_NE(squeeze, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(squeeze->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 1)\n"
            "tmp2 = ops.Squeeze(tmp1, 2)\n"
            "tmp3 = ops.Squeeze(tmp2, 2)\n"
            "tmp4 = ops.Store(\"Squeeze_0:0\", tmp3)\n");
  ExpectReshapeAxisChange(kernel, {0, 1, 2, 3, 4}, {"s0", "1", "2", "1", "1"}, {0, 1}, {"s0", "2"});
}

TEST_F(LoopNodeLoweringUT, LoweringUnsqueezeV3) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto axes = es_graph_->CreateVector({0, 1});
    auto unsqueeze = es::UnsqueezeV3(data0, axes);
    unsqueeze.SetSymbolShape({"1", "1", "s0", "2"});
    es_graph_->SetOutput(unsqueeze, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto unsqueeze = cg->FindFirstNodeMatchType("UnsqueezeV3");
  ASSERT_NE(unsqueeze, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(unsqueeze->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 0)\n"
            "tmp2 = ops.Unsqueeze(tmp1, 1)\n"
            "tmp3 = ops.StoreReshape(\"UnsqueezeV3_1:0\", tmp2)\n");
  ExpectReshapeAxisChange(kernel, {0, 1}, {"s0", "2"}, {0, 1, 2, 3}, {"1", "1", "s0", "2"});
}

TEST_F(LoopNodeLoweringUT, LoweringSqueezeV3) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "1", "2", "1", "1"});
    auto axes = es_graph_->CreateVector({1, 3, -1});
    auto squeeze = es::SqueezeV3(data0, axes);
    squeeze.SetSymbolShape({"s0", "2"});
    es_graph_->SetOutput(squeeze, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto squeeze = cg->FindFirstNodeMatchType("SqueezeV3");
  ASSERT_NE(squeeze, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(squeeze->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 1)\n"
            "tmp2 = ops.Squeeze(tmp1, 2)\n"
            "tmp3 = ops.Squeeze(tmp2, 2)\n"
            "tmp4 = ops.Store(\"SqueezeV3_1:0\", tmp3)\n");
  ExpectReshapeAxisChange(kernel, {0, 1, 2, 3, 4}, {"s0", "1", "2", "1", "1"}, {0, 1}, {"s0", "2"});
}

// axes 输入未连接时按"压掉所有长度为 1 的轴"处理（与符号推导语义一致，不能因此回退）
TEST_F(LoopNodeLoweringUT, LoweringSqueezeV3WithoutAxes) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "1", "2", "1"});
    auto squeeze = es::SqueezeV3(data0);
    squeeze.SetSymbolShape({"s0", "2"});
    es_graph_->SetOutput(squeeze, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto squeeze = cg->FindFirstNodeMatchType("SqueezeV3");
  ASSERT_NE(squeeze, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(squeeze->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 1)\n"
            "tmp2 = ops.Squeeze(tmp1, 2)\n"
            "tmp3 = ops.Store(\"SqueezeV3_0:0\", tmp2)\n");
}

// m007/m049 的 "盒 -> SqueezeV3 -> TransposeD" 链：SqueezeV3 无 lowering 时整段盒会回退，
// 这里覆盖 SqueezeV3 与 Transpose 同图时两者都能落到非 extern kernel
TEST_F(LoopNodeLoweringUT, LoweringSqueezeV3ThenTranspose) {
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "1", "s1", "s2"});
    auto axes = es_graph_->CreateVector({1});
    auto squeeze = es::SqueezeV3(data0, axes);
    squeeze.SetSymbolShape({"s0", "s1", "s2"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{0, 2, 1});
    auto transpose = es::Transpose(squeeze, perms);
    transpose.SetSymbolShape({"s0", "s2", "s1"});
    es_graph_->SetOutput(transpose, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto squeeze = cg->FindFirstNodeMatchType("SqueezeV3");
  ASSERT_NE(squeeze, nullptr);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto squeeze_kernel = ge::loop::GetKernelBox(squeeze->GetOutDataAnchor(0));
  ASSERT_FALSE(squeeze_kernel.IsExternKernel());
  auto transpose = cg->FindFirstNodeMatchType("Transpose");
  ASSERT_NE(transpose, nullptr);
  auto transpose_kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  ASSERT_FALSE(transpose_kernel.IsExternKernel());
  EXPECT_NE(transpose_kernel.Readable().find("ops.Permute"), std::string::npos);
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, LoweringSqueezeLowerAxisIsNull) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "1", "s1"});
    auto squeezed = es::Squeeze(data0, {});
    squeezed.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(squeezed, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto squeezed = cg->FindNode("Squeeze_0");
  ASSERT_NE(squeezed, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(squeezed->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 1)\n"
            "tmp2 = ops.Store(\"Squeeze_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringDivNoNan) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "6", "s1"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "3", "0"});
    auto divnonan = es::DivNoNan(data0, data1);
    divnonan.SetSymbolShape({"1", "2", "0"});
    es_graph_->SetOutput(divnonan, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto divnonan = cg->FindFirstNodeMatchType("DivNoNan");
  ASSERT_NE(divnonan, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(divnonan->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Scalar(\"DT_FLOAT(0)\")\n"
            "tmp4 = ops.Scalar(\"DT_FLOAT(0)\")\n"
            "tmp5 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp6 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp7 = ops.Eq(tmp2, tmp6)\n"
            "tmp8 = ops.Div(tmp0, tmp2)\n"
            "tmp9 = ops.Where(tmp7, tmp6, tmp8)\n"
            "tmp10 = ops.Store(\"DivNoNan_0:0\", tmp9)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringLeakyRelu) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "6", "s1"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "3", "0"});
    auto leakyrelu = es::LeakyRelu(data0);
    leakyrelu.SetSymbolShape({"1", "2", "0"});
    es_graph_->SetOutput(leakyrelu, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto leakyrelu = cg->FindFirstNodeMatchType("LeakyRelu");
  ASSERT_NE(leakyrelu, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(leakyrelu->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.LeakyRelu(tmp0, 0)\n"
            "tmp2 = ops.Store(\"LeakyRelu_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringLeakyReluGrad) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "s1", "s2"});
    auto leakyrelu = es::LeakyReluGrad(data0, data1, 0.0);
    leakyrelu.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(leakyrelu, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto leakyrelugrad = cg->FindFirstNodeMatchType("LeakyReluGrad");
  ASSERT_NE(leakyrelugrad, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(leakyrelugrad->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Scalar(\"DT_FLOAT(0.0)\")\n"
            "tmp4 = ops.Broadcast(tmp3, \"[]->[d0, d1, d2]\")\n"
            "tmp5 = ops.Scalar(\"DT_FLOAT(0.0000000)\")\n"
            "tmp6 = ops.Broadcast(tmp5, \"[]->[d0, d1, d2]\")\n"
            "tmp7 = ops.Mul(tmp1, tmp6)\n"
            "tmp8 = ops.Gt(tmp2, tmp4)\n"
            "tmp9 = ops.Where(tmp8, tmp1, tmp7)\n"
            "tmp10 = ops.Store(\"LeakyReluGrad_0:0\", tmp9)\n");
}

TEST_F(LoopNodeLoweringUT, LogLowering) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto log = es::Log(x, 2.0, 2.0, 1.0);

    log.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(log, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto log = cg->FindNode("Log_0");
  ASSERT_NE(log, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(log), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(log->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Scalar(\"DT_FLOAT(2.0000000)\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[]->[d0, d1, d2]\")\n"
            "tmp3 = ops.Mul(tmp0, tmp2)\n"
            "tmp4 = ops.Scalar(\"DT_FLOAT(1.0000000)\")\n"
            "tmp5 = ops.Broadcast(tmp4, \"[]->[d0, d1, d2]\")\n"
            "tmp6 = ops.Add(tmp3, tmp5)\n"
            "tmp7 = ops.Ln(tmp6)\n"
            "tmp8 = ops.Scalar(\"DT_FLOAT(1.44269502162933349609)\")\n"
            "tmp9 = ops.Broadcast(tmp8, \"[]->[d0, d1, d2]\")\n"
            "tmp10 = ops.Mul(tmp7, tmp9)\n"
            "tmp11 = ops.Store(\"Log_0:0\", tmp10)\n");
}

TEST_F(LoopNodeLoweringUT, LogLoweringDefault) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto log = es::Log(x);

    log.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(log, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto log = cg->FindNode("Log_0");
  ASSERT_NE(log, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(log), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(log->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Ln(tmp0)\n"
            "tmp2 = ops.Store(\"Log_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringPackLastDim_Fuse) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto pack = es::Pack({data0, data0}, 2, 2);
    pack.SetSymbolShape({"s0", "2", "2"});
    es_graph_->SetOutput(pack, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  for (const auto &node : cg->GetAllNodes()) {
    std::cout << node->GetNamePtr() << std::endl;
  }
  auto pack = cg->FindNode("Pack_0");
  ASSERT_NE(pack, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(pack->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringPackLastDim_NoFuse) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto pack = es::Pack({data0, data0, data0, data0, data0, data0, data0, data0, data0, data0, data0, data0, data0,
                          data0, data0, data0, data0},
                         2, 17);
    data0.SetSymbolShape({"s0", "2"});
    pack.SetSymbolShape({"s0", "2", "2"});
    es_graph_->SetOutput(pack, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  for (const auto &node : cg->GetAllNodes()) {
    std::cout << node->GetNamePtr() << std::endl;
  }
  auto pack = cg->FindNode("Pack_0");
  ASSERT_NE(pack, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(pack->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, LoweringPackNonLastDim) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto pack = es::Pack({data0, data0}, 1, 2);
    pack.SetSymbolShape({"s0", "2", "2"});
    es_graph_->SetOutput(pack, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  for (const auto &node : cg->GetAllNodes()) {
    std::cout << node->GetNamePtr() << std::endl;
  }
  auto pack = cg->FindNode("Pack_0");
  ASSERT_NE(pack, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(pack->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.StoreConcat(\"Pack_0:0\", [tmp0, tmp1], concat_dim=1)\n");
}

TEST_F(LoopNodeLoweringUT, ReshapeLowering1) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"5"});
    auto reshape = es::Reshape(x, shape);
    reshape.SetSymbolShape({"s0", "1", "s1", "s2", "1"});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(reshape->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 1)\n"
            "tmp2 = ops.Unsqueeze(tmp1, 4)\n"
            "tmp3 = ops.StoreReshape(\"Reshape_0:0\", tmp2)\n");
}

TEST_F(LoopNodeLoweringUT, ReshapeLowering2) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "1", "s1", "1"});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"2"});
    auto reshape = es::Reshape(x, shape);
    reshape.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(reshape->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 1)\n"
            "tmp2 = ops.Squeeze(tmp1, 2)\n"
            "tmp3 = ops.StoreReshape(\"Reshape_0:0\", tmp2)\n");
}

TEST_F(LoopNodeLoweringUT, ReshapeLowering3) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.GetEsbTensor()->SetSymbolShape({Symbol(2), Symbol(3), Symbol(2), Symbol(3)});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"3"});
    auto reshape = es::Reshape(x, shape);
    reshape.GetEsbTensor()->SetSymbolShape({Symbol(2), Symbol(6), Symbol(3)});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(reshape->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsExternKernel());
  //   EXPECT_EQ(kernel.Readable(),
  //   "tmp0 = ops.Load(\"x:0\")\n"
  // "tmp1 = ops.Reshape(tmp0, [2, 3, 2, 3] -> [2, 6, 3])\n"
  // "tmp2 = ops.Store(\"Reshape_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, ReshapeLowering4) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.GetEsbTensor()->SetSymbolShape({Symbol(2), Symbol(6), Symbol(3)});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"4"});
    auto reshape = es::Reshape(x, shape);
    reshape.GetEsbTensor()->SetSymbolShape({Symbol(2), Symbol(3), Symbol(2), Symbol(3)});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(reshape->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel.IsExternKernel());
  //   EXPECT_EQ(kernel.Readable(),
  //   "tmp0 = ops.Load(\"x:0\")\n"
  // "tmp1 = ops.Reshape(tmp0, [2, 6, 3] -> [2, 3, 2, 3])\n"
  // "tmp2 = ops.Store(\"Reshape_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, ReshapeLowering5) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.GetEsbTensor()->SetSymbolShape({Symbol(128), Symbol(16)});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"3"});
    auto reshape = es::Reshape(x, shape);
    reshape.GetEsbTensor()->SetSymbolShape({Symbol(128), Symbol(1), Symbol(16)});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(reshape->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 1)\n"
            "tmp2 = ops.StoreReshape(\"Reshape_0:0\", tmp1)\n");
}

TEST_F(LoopNodeLoweringUT, ReshapeLoweringFailure1) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"3"});
    auto reshape = es::Reshape(x, shape);
    reshape.SetSymbolShape({"s0", "s1", "s3"});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_NE(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, ReshapeLoweringFailure2) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"4"});
    auto reshape = es::Reshape(x, shape);
    reshape.SetSymbolShape({"s0", "s1", "s3", "s4"});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_NE(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, ReshapeLoweringFailure3) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"2"});
    auto reshape = es::Reshape(x, shape);
    reshape.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_NE(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, ReshapeLoweringFailure4) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto shape = es_graph_->CreateInput(1, "shape", nullptr);
    shape.SetSymbolShape({"2"});
    auto reshape = es::Reshape(x, shape, 0, 1);
    reshape.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(reshape, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto reshape = cg->FindNode("Reshape_0");
  ASSERT_NE(reshape, nullptr);

  ASSERT_NE(LoweringManager::Lowering(reshape), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, LoweringExpandDims) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto axis = CreateConst(*es_graph_, ge::DT_INT32, {1}, std::vector<int32_t>{2});
    auto expanddims = es::ExpandDims(data0, axis);
    expanddims.SetSymbolShape({"s0", "2", "1"});
    auto axis1 = CreateConst(*es_graph_, ge::DT_INT64, {1}, std::vector<int64_t>{2});
    auto expanddims1 = es::ExpandDims(data0, axis1);
    expanddims1.SetSymbolShape({"s0", "2", "1"});
    auto axis2 = CreateConst(*es_graph_, ge::DT_INT16, {1}, std::vector<int16_t>{2});
    auto expanddims2 = es::ExpandDims(data0, axis2);
    expanddims2.SetSymbolShape({"s0", "2", "1"});
    es_graph_->SetOutput(expanddims, 0);
    es_graph_->SetOutput(expanddims1, 1);
    es_graph_->SetOutput(expanddims2, 2);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto expanddims = cg->FindNode("ExpandDims_1");
  ASSERT_NE(expanddims, nullptr);
  auto expanddims1 = cg->FindNode("ExpandDims_3");
  ASSERT_NE(expanddims1, nullptr);
  auto expanddims2 = cg->FindNode("ExpandDims_5");
  ASSERT_NE(expanddims2, nullptr);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(expanddims->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 2)\n"
            "tmp2 = ops.StoreReshape(\"ExpandDims_1:0\", tmp1)\n");

  auto kernel1 = ge::loop::GetKernelBox(expanddims1->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel1.IsExternKernel());
  EXPECT_EQ(kernel1.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 2)\n"
            "tmp2 = ops.StoreReshape(\"ExpandDims_3:0\", tmp1)\n");
  ExpectReshapeAxisChange(kernel, {0, 1}, {"s0", "2"}, {0, 1, 2}, {"s0", "2", "1"});
  ExpectReshapeAxisChange(kernel1, {0, 1}, {"s0", "2"}, {0, 1, 2}, {"s0", "2", "1"});

  auto kernel2 = ge::loop::GetKernelBox(expanddims2->GetOutDataAnchor(0));
  ASSERT_TRUE(kernel2.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, SelectLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "s1"});
    auto data2 = es_graph_->CreateInput(2, "data2", nullptr);
    data2.SetSymbolShape({"s0", "s1"});
    auto select = es::Select(data0, data1, data2);
    select.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(select, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto select = cg->FindNode("Select_0");
  ASSERT_NE(select, nullptr);
  auto nodeptr1 = cg->FindNode("data0");
  auto tmp_desc = nodeptr1->GetOpDesc()->MutableOutputDesc(0);
  tmp_desc->SetDataType(DT_UINT8);
  tmp_desc->SetOriginDataType(DT_UINT8);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(select->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 1)\n"
            "tmp2 = ops.Broadcast(tmp1, \"[d0, 1]->[d0, d1]\")\n"
            "tmp3 = ops.Load(\"data1:0\")\n"
            "tmp4 = ops.Load(\"data2:0\")\n"
            "tmp5 = ops.Where(tmp2, tmp3, tmp4)\n"
            "tmp6 = ops.Store(\"Select_0:0\", tmp5)\n");
}

TEST_F(LoopNodeLoweringUT, ApplyAdagradDLowering) {
  [this]() {
    auto var = es_graph_->CreateInput(0, "var", nullptr);
    var.SetSymbolShape({"s0", "s1", "s2"});
    auto accum = es_graph_->CreateInput(1, "accum", nullptr);
    accum.SetSymbolShape({"s0", "s1", "s2"});
    auto lr = es_graph_->CreateInput(2, "lr", nullptr);
    lr.SetSymbolShape({});
    auto grad = es_graph_->CreateInput(3, "grad", nullptr);
    grad.SetSymbolShape({"s0", "s1", "s2"});
    auto rst = es::ApplyAdagradD(var, accum, lr, grad);
    rst.accum.SetSymbolShape({"s0", "s1", "s2"});
    rst.var.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(rst.var, 0);
    es_graph_->SetOutput(rst.accum, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto nodeptr = cg->FindNode("ApplyAdagradD_0");

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(0));
  ASSERT_FALSE(asc_kernel.IsExternKernel());
  EXPECT_EQ(asc_kernel.Readable(),
            "tmp0 = ops.Load(\"accum:0\")\n"
            "tmp1 = ops.Load(\"grad:0\")\n"
            "tmp2 = ops.Load(\"grad:0\")\n"
            "tmp3 = ops.Load(\"grad:0\")\n"
            "tmp4 = ops.Mul(tmp3, tmp3)\n"
            "tmp5 = ops.Add(tmp0, tmp4)\n"
            "tmp6 = ops.Load(\"var:0\")\n"
            "tmp7 = ops.Load(\"lr:0\")\n"
            "tmp8 = ops.Broadcast(tmp7, \"[]->[d0, d1, d2]\")\n"
            "tmp9 = ops.Sqrt(tmp5)\n"
            "tmp10 = ops.Mul(tmp8, tmp3)\n"
            "tmp11 = ops.Div(tmp10, tmp9)\n"
            "tmp12 = ops.Sub(tmp6, tmp11)\n"
            "tmp13 = ops.Store(\"ApplyAdagradD_0:0\", tmp12)\n");

  loop::KernelBox asc_kernel1 = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(1));
  ASSERT_FALSE(asc_kernel1.IsExternKernel());
  EXPECT_EQ(asc_kernel1.Readable(),
            "tmp0 = ops.Load(\"accum:0\")\n"
            "tmp1 = ops.Load(\"grad:0\")\n"
            "tmp2 = ops.Load(\"grad:0\")\n"
            "tmp3 = ops.Mul(tmp2, tmp2)\n"
            "tmp4 = ops.Add(tmp0, tmp3)\n"
            "tmp5 = ops.Store(\"ApplyAdagradD_0:1\", tmp4)\n");
}

TEST_F(LoopNodeLoweringUT, ApplyAdagradDLowering1) {
  [this]() {
    auto var = es_graph_->CreateInput(0, "var", nullptr);
    var.SetSymbolShape({"s0", "s1", "s2"});
    auto accum = es_graph_->CreateInput(1, "accum", nullptr);
    accum.SetSymbolShape({"s0", "s1", "s2"});
    auto lr = es_graph_->CreateInput(2, "lr", nullptr);
    lr.SetSymbolShape({});
    auto grad = es_graph_->CreateInput(3, "grad", nullptr);
    grad.SetSymbolShape({"s0", "s1", "s2"});
    auto rst = es::ApplyAdagradD(var, accum, lr, grad, false);
    rst.accum.SetSymbolShape({"s0", "s1", "s2"});
    rst.var.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(rst.var, 0);
    es_graph_->SetOutput(rst.accum, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto nodeptr = cg->FindNode("ApplyAdagradD_0");

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(0));
  ASSERT_FALSE(asc_kernel.IsExternKernel());
  EXPECT_EQ(asc_kernel.Readable(),
            "tmp0 = ops.Load(\"accum:0\")\n"
            "tmp1 = ops.Load(\"grad:0\")\n"
            "tmp2 = ops.Load(\"var:0\")\n"
            "tmp3 = ops.Load(\"lr:0\")\n"
            "tmp4 = ops.Broadcast(tmp3, \"[]->[d0, d1, d2]\")\n"
            "tmp5 = ops.Sqrt(tmp0)\n"
            "tmp6 = ops.Mul(tmp4, tmp1)\n"
            "tmp7 = ops.Div(tmp6, tmp5)\n"
            "tmp8 = ops.Sub(tmp2, tmp7)\n"
            "tmp9 = ops.Store(\"ApplyAdagradD_0:0\", tmp8)\n");

  loop::KernelBox asc_kernel1 = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(1));
  ASSERT_FALSE(asc_kernel1.IsExternKernel());
  EXPECT_EQ(asc_kernel1.Readable(),
            "tmp0 = ops.Load(\"accum:0\")\n"
            "tmp1 = ops.Store(\"ApplyAdagradD_0:1\", tmp0)\n");
}

TEST_F(LoopNodeLoweringUT, ApplyAdamDLowering) {
  [this]() {
    auto var = es_graph_->CreateInput(0, "var", nullptr);
    var.SetSymbolShape({"s0", "s1", "s2"});
    auto m = es_graph_->CreateInput(1, "m", nullptr);
    m.SetSymbolShape({"s0", "s1", "s2"});
    auto v = es_graph_->CreateInput(2, "v", nullptr);
    v.SetSymbolShape({"s0", "s1", "s2"});
    auto beta1_power = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.08});
    beta1_power.SetSymbolShape({});
    auto beta2_power = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.25});
    beta2_power.SetSymbolShape({});
    auto lr = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.13});
    lr.SetSymbolShape({});
    auto beta1 = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.77});
    beta1.SetSymbolShape({});
    auto beta2 = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.05});
    beta2.SetSymbolShape({});
    auto epsilon = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.53});
    epsilon.SetSymbolShape({});
    auto grad = es_graph_->CreateInput(3, "grad", nullptr);
    grad.SetSymbolShape({"s0", "s1", "s2"});
    auto rst = es::ApplyAdamD(var, m, v, beta1_power, beta2_power, lr, beta1, beta2, epsilon, grad);
    rst.var.SetSymbolShape({"s0", "s1", "s2"});
    rst.m.SetSymbolShape({"s0", "s1", "s2"});
    rst.v.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(rst.var, 0);
    es_graph_->SetOutput(rst.m, 1);
    es_graph_->SetOutput(rst.v, 2);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto nodeptr = cg->FindNode("ApplyAdamD_6");

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(0));
  ASSERT_FALSE(asc_kernel.IsExternKernel());
  EXPECT_EQ(asc_kernel.Readable(),
            "tmp0 = ops.Load(\"var:0\")\n"
            "tmp1 = ops.Load(\"m:0\")\n"
            "tmp2 = ops.Load(\"m:0\")\n"
            "tmp3 = ops.Load(\"v:0\")\n"
            "tmp4 = ops.Load(\"v:0\")\n"
            "tmp5 = ops.Scalar(\"DT_FLOAT(0.23000001907348632812)\")\n"
            "tmp6 = ops.Broadcast(tmp5, \"[]->[d0, d1, d2]\")\n"
            "tmp7 = ops.Scalar(\"DT_FLOAT(0.94999998807907104492)\")\n"
            "tmp8 = ops.Broadcast(tmp7, \"[]->[d0, d1, d2]\")\n"
            "tmp9 = ops.Scalar(\"DT_FLOAT(5.29999971389770507812e-01)\")\n"
            "tmp10 = ops.Broadcast(tmp9, \"[]->[d0, d1, d2]\")\n"
            "tmp11 = ops.Load(\"grad:0\")\n"
            "tmp12 = ops.Load(\"grad:0\")\n"
            "tmp13 = ops.Load(\"grad:0\")\n"
            "tmp14 = ops.Sub(tmp13, tmp2)\n"
            "tmp15 = ops.Mul(tmp6, tmp14)\n"
            "tmp16 = ops.Add(tmp2, tmp15)\n"
            "tmp17 = ops.Scalar(\"DT_FLOAT(0.12237314134836196899)\")\n"
            "tmp18 = ops.Broadcast(tmp17, \"[]->[d0, d1, d2]\")\n"
            "tmp19 = ops.Mul(tmp13, tmp13)\n"
            "tmp20 = ops.Sub(tmp19, tmp4)\n"
            "tmp21 = ops.Mul(tmp8, tmp20)\n"
            "tmp22 = ops.Add(tmp4, tmp21)\n"
            "tmp23 = ops.Sqrt(tmp22)\n"
            "tmp24 = ops.Add(tmp10, tmp23)\n"
            "tmp25 = ops.Div(tmp16, tmp24)\n"
            "tmp26 = ops.Mul(tmp18, tmp25)\n"
            "tmp27 = ops.Sub(tmp0, tmp26)\n"
            "tmp28 = ops.Store(\"ApplyAdamD_6:0\", tmp27)\n");

  loop::KernelBox asc_kernel1 = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(1));
  ASSERT_FALSE(asc_kernel1.IsExternKernel());
  EXPECT_EQ(asc_kernel1.Readable(),
            "tmp0 = ops.Load(\"m:0\")\n"
            "tmp1 = ops.Load(\"m:0\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT(0.23000001907348632812)\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Load(\"grad:0\")\n"
            "tmp5 = ops.Sub(tmp4, tmp1)\n"
            "tmp6 = ops.Mul(tmp3, tmp5)\n"
            "tmp7 = ops.Add(tmp1, tmp6)\n"
            "tmp8 = ops.Store(\"ApplyAdamD_6:1\", tmp7)\n");

  loop::KernelBox asc_kernel2 = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(2));
  ASSERT_FALSE(asc_kernel2.IsExternKernel());
  EXPECT_EQ(asc_kernel2.Readable(),
            "tmp0 = ops.Load(\"v:0\")\n"
            "tmp1 = ops.Load(\"v:0\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT(0.94999998807907104492)\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Load(\"grad:0\")\n"
            "tmp5 = ops.Load(\"grad:0\")\n"
            "tmp6 = ops.Mul(tmp5, tmp5)\n"
            "tmp7 = ops.Sub(tmp6, tmp1)\n"
            "tmp8 = ops.Mul(tmp3, tmp7)\n"
            "tmp9 = ops.Add(tmp1, tmp8)\n"
            "tmp10 = ops.Store(\"ApplyAdamD_6:2\", tmp9)\n");
}

TEST_F(LoopNodeLoweringUT, ApplyAdamDLowering1) {
  [this]() {
    auto var = es_graph_->CreateInput(0, "var", nullptr);
    var.SetSymbolShape({"s0", "s1", "s2"});
    auto m = es_graph_->CreateInput(1, "m", nullptr);
    m.SetSymbolShape({"s0", "s1", "s2"});
    auto v = es_graph_->CreateInput(2, "v", nullptr);
    v.SetSymbolShape({"s0", "s1", "s2"});
    auto beta1_power = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.08});
    beta1_power.SetSymbolShape({});
    auto beta2_power = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.25});
    beta2_power.SetSymbolShape({});
    auto lr = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.13});
    lr.SetSymbolShape({});
    auto beta1 = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.77});
    beta1.SetSymbolShape({});
    auto beta2 = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.05});
    beta2.SetSymbolShape({});
    auto epsilon = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.53});
    epsilon.SetSymbolShape({});
    auto grad = es_graph_->CreateInput(3, "grad", nullptr);
    grad.SetSymbolShape({"s0", "s1", "s2"});
    auto rst = es::ApplyAdamD(var, m, v, beta1_power, beta2_power, lr, beta1, beta2, epsilon, grad, false, true);
    rst.var.SetSymbolShape({"s0", "s1", "s2"});
    rst.m.SetSymbolShape({"s0", "s1", "s2"});
    rst.v.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(rst.var, 0);
    es_graph_->SetOutput(rst.m, 1);
    es_graph_->SetOutput(rst.v, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto nodeptr = cg->FindNode("ApplyAdamD_6");

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(0));
  ASSERT_FALSE(asc_kernel.IsExternKernel());
  EXPECT_EQ(asc_kernel.Readable(),
            "tmp0 = ops.Load(\"var:0\")\n"
            "tmp1 = ops.Load(\"m:0\")\n"
            "tmp2 = ops.Load(\"m:0\")\n"
            "tmp3 = ops.Load(\"v:0\")\n"
            "tmp4 = ops.Load(\"v:0\")\n"
            "tmp5 = ops.Scalar(\"DT_FLOAT(7.69999980926513671875e-01)\")\n"
            "tmp6 = ops.Broadcast(tmp5, \"[]->[d0, d1, d2]\")\n"
            "tmp7 = ops.Scalar(\"DT_FLOAT(0.23000001907348632812)\")\n"
            "tmp8 = ops.Scalar(\"DT_FLOAT(0.23000001907348632812)\")\n"
            "tmp9 = ops.Broadcast(tmp8, \"[]->[d0, d1, d2]\")\n"
            "tmp10 = ops.Broadcast(tmp8, \"[]->[d0, d1, d2]\")\n"
            "tmp11 = ops.Scalar(\"DT_FLOAT(0.94999998807907104492)\")\n"
            "tmp12 = ops.Broadcast(tmp11, \"[]->[d0, d1, d2]\")\n"
            "tmp13 = ops.Scalar(\"DT_FLOAT(5.29999971389770507812e-01)\")\n"
            "tmp14 = ops.Broadcast(tmp13, \"[]->[d0, d1, d2]\")\n"
            "tmp15 = ops.Load(\"grad:0\")\n"
            "tmp16 = ops.Load(\"grad:0\")\n"
            "tmp17 = ops.Load(\"grad:0\")\n"
            "tmp18 = ops.Load(\"grad:0\")\n"
            "tmp19 = ops.Sub(tmp18, tmp2)\n"
            "tmp20 = ops.Mul(tmp10, tmp19)\n"
            "tmp21 = ops.Add(tmp2, tmp20)\n"
            "tmp22 = ops.Scalar(\"DT_FLOAT(0.12237314134836196899)\")\n"
            "tmp23 = ops.Broadcast(tmp22, \"[]->[d0, d1, d2]\")\n"
            "tmp24 = ops.Mul(tmp18, tmp18)\n"
            "tmp25 = ops.Sub(tmp24, tmp4)\n"
            "tmp26 = ops.Mul(tmp12, tmp25)\n"
            "tmp27 = ops.Add(tmp4, tmp26)\n"
            "tmp28 = ops.Sqrt(tmp27)\n"
            "tmp29 = ops.Add(tmp14, tmp28)\n"
            "tmp30 = ops.Mul(tmp10, tmp18)\n"
            "tmp31 = ops.Mul(tmp21, tmp6)\n"
            "tmp32 = ops.Add(tmp31, tmp30)\n"
            "tmp33 = ops.Div(tmp32, tmp29)\n"
            "tmp34 = ops.Mul(tmp23, tmp33)\n"
            "tmp35 = ops.Sub(tmp0, tmp34)\n"
            "tmp36 = ops.Store(\"ApplyAdamD_6:0\", tmp35)\n");

  loop::KernelBox asc_kernel1 = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(1));
  ASSERT_FALSE(asc_kernel1.IsExternKernel());
  EXPECT_EQ(asc_kernel1.Readable(),
            "tmp0 = ops.Load(\"m:0\")\n"
            "tmp1 = ops.Load(\"m:0\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT(0.23000001907348632812)\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Load(\"grad:0\")\n"
            "tmp5 = ops.Sub(tmp4, tmp1)\n"
            "tmp6 = ops.Mul(tmp3, tmp5)\n"
            "tmp7 = ops.Add(tmp1, tmp6)\n"
            "tmp8 = ops.Store(\"ApplyAdamD_6:1\", tmp7)\n");

  loop::KernelBox asc_kernel2 = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(2));
  ASSERT_FALSE(asc_kernel2.IsExternKernel());
  EXPECT_EQ(asc_kernel2.Readable(),
            "tmp0 = ops.Load(\"v:0\")\n"
            "tmp1 = ops.Load(\"v:0\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT(0.94999998807907104492)\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Load(\"grad:0\")\n"
            "tmp5 = ops.Load(\"grad:0\")\n"
            "tmp6 = ops.Mul(tmp5, tmp5)\n"
            "tmp7 = ops.Sub(tmp6, tmp1)\n"
            "tmp8 = ops.Mul(tmp3, tmp7)\n"
            "tmp9 = ops.Add(tmp1, tmp8)\n"
            "tmp10 = ops.Store(\"ApplyAdamD_6:2\", tmp9)\n");
}

TEST_F(LoopNodeLoweringUT, ApplyAdamDLowering2_beta1_power_eq_1) {
  [this]() {
    auto var = es_graph_->CreateInput(0, "var", nullptr);
    var.SetSymbolShape({"s0", "s1", "s2"});
    auto m = es_graph_->CreateInput(1, "m", nullptr);
    m.SetSymbolShape({"s0", "s1", "s2"});
    auto v = es_graph_->CreateInput(2, "v", nullptr);
    v.SetSymbolShape({"s0", "s1", "s2"});
    auto beta1_power = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{1});
    beta1_power.SetSymbolShape({});
    auto beta2_power = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.25});
    beta2_power.SetSymbolShape({});
    auto lr = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.13});
    lr.SetSymbolShape({});
    auto beta1 = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.77});
    beta1.SetSymbolShape({});
    auto beta2 = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.05});
    beta2.SetSymbolShape({});
    auto epsilon = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{0.53});
    epsilon.SetSymbolShape({});
    auto grad = es_graph_->CreateInput(3, "grad", nullptr);
    grad.SetSymbolShape({"s0", "s1", "s2"});
    auto rst = es::ApplyAdamD(var, m, v, beta1_power, beta2_power, lr, beta1, beta2, epsilon, grad, false, true);
    rst.var.SetSymbolShape({"s0", "s1", "s2"});
    rst.m.SetSymbolShape({"s0", "s1", "s2"});
    rst.v.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(rst.var, 0);
    es_graph_->SetOutput(rst.m, 1);
    es_graph_->SetOutput(rst.v, 1);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto nodeptr = cg->FindNode("ApplyAdamD_6");

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(0));
  ASSERT_TRUE(asc_kernel.IsExternKernel());
}

TEST_F(LoopNodeLoweringUT, ApplyGradientDescentLowering) {
  [this]() {
    auto var = es_graph_->CreateInput(0, "var", nullptr);
    var.SetSymbolShape({"s0", "s1", "s2"});
    auto alpha = es_graph_->CreateInput(1, "alpha", nullptr);
    alpha.SetSymbolShape({});
    auto delta = es_graph_->CreateInput(2, "delta", nullptr);
    delta.SetSymbolShape({"s0", "s1", "s2"});
    auto rst = es::ApplyGradientDescent(var, alpha, delta);
    rst.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(rst, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto nodeptr = cg->FindNode("ApplyGradientDescent_0");

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(nodeptr->GetOutDataAnchor(0));
  ASSERT_FALSE(asc_kernel.IsExternKernel());
  EXPECT_EQ(asc_kernel.Readable(),
            "tmp0 = ops.Load(\"var:0\")\n"
            "tmp1 = ops.Load(\"alpha:0\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[]->[d0, d1, d2]\")\n"
            "tmp3 = ops.Load(\"delta:0\")\n"
            "tmp4 = ops.Mul(tmp3, tmp2)\n"
            "tmp5 = ops.Sub(tmp0, tmp4)\n"
            "tmp6 = ops.Store(\"ApplyGradientDescent_0:0\", tmp5)\n");
}

class TestCounter : public Counter {
 public:
  TestCounter() = default;
  virtual ~TestCounter() = default;
  virtual int64_t NextId() {
    return id_++;
  };

 private:
  int64_t id_ = 0;
};

TEST_F(LoopNodeLoweringUT, SimpleLoweringName) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto abs = es::Abs(x);
    abs.SetSymbolShape({"s0", "s1", "s2"});
    auto abs1 = es::Abs(abs);
    abs1.SetSymbolShape({"s0", "s1", "s2"});
    auto sum = es::ReduceSumD(abs1, {-1}, true);
    es_graph_->SetOutput(sum, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  CounterPtr counter = new TestCounter;
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  ASSERT_EQ(LoweringManager::FusedLoopToAscBackendOp(cg, kAscBackendFuseConfig, counter), GRAPH_SUCCESS);
  delete counter;
}

TEST_F(LoopNodeLoweringUT, TransposeLoweringByPass) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{1, 0, 2});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"s1", "s0", "s2"});
    es_graph_->SetOutput(transpose, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);

  ASSERT_NE(LoweringManager::Lowering(transpose), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, TransposeLoweringInt32) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{1, 0, 2});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"s1", "s0", "s2"});
    es_graph_->SetOutput(transpose, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto data0 = cg->FindNode("x");
  ASSERT_NE(data0, nullptr);
  auto input0_desc = data0->GetOpDesc()->MutableOutputDesc(0);
  input0_desc->SetDataType(DT_INT32);
  input0_desc->SetOriginDataType(DT_INT32);

  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);

  ASSERT_NE(LoweringManager::Lowering(transpose), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, TransposeLowering1) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"16", "32", "64"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{1, 0, 2});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"32", "16", "64"});
    es_graph_->SetOutput(transpose, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(transpose), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Permute(tmp0, \"[d0, d1, d2]->[d1, d0, d2]\")\n"
            "tmp2 = ops.Store(\"Transpose_1:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, TransposeLowering2) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data0.SetSymbolShape({"16", "64", "1"});
    data1.SetSymbolShape({"16", "64", "32"});
    auto add = es::Add(data0, data1);
    add.SetSymbolShape({"16", "64", "32"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT64, {3}, std::vector<int64_t>{0, 2, 1});
    auto transpose = es::Transpose(add, perms);
    transpose.SetSymbolShape({"16", "32", "64"});
    es_graph_->SetOutput(transpose, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto transpose = cg->FindNode("Transpose_2");
  ASSERT_NE(transpose, nullptr);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto add = cg->FindNode("Add_0");
  auto kernel = ge::loop::GetKernelBox(add->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Type(), ge::loop::FuseType::kPointwise);
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Broadcast(tmp0, \"[d0, d1, 1]->[d0, d1, d2]\")\n"
            "tmp2 = ops.Load(\"data1:0\")\n"
            "tmp3 = ops.Add(tmp1, tmp2)\n"
            "tmp4 = ops.Store(\"Add_0:0\", tmp3)\n");
  kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Add_0:0\")\n"
            "tmp1 = ops.Permute(tmp0, \"[d0, d1, d2]->[d0, d2, d1]\")\n"
            "tmp2 = ops.Store(\"Transpose_2:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, TransposeLowering3) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"16", "32", "64"});
    auto abs0 = es::Abs(data0);
    abs0.SetSymbolShape({"16", "32", "64"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT64, {3}, std::vector<int64_t>{0, 2, 1});
    auto transpose = es::Transpose(abs0, perms);
    transpose.SetSymbolShape({"16", "64", "32"});
    auto abs1 = es::Abs(transpose);
    abs1.SetSymbolShape({"16", "64", "32"});
    es_graph_->SetOutput(abs1, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto abs0 = cg->FindNode("Abs_0");
  auto transpose = cg->FindNode("Transpose_2");
  auto abs = cg->FindNode("Abs_3");
  ASSERT_NE(abs0, nullptr);
  ASSERT_NE(transpose, nullptr);
  ASSERT_NE(abs, nullptr);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(abs0->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_0:0\", tmp1)\n");

  kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Abs_0:0\")\n"
            "tmp1 = ops.Permute(tmp0, \"[d0, d1, d2]->[d0, d2, d1]\")\n"
            "tmp2 = ops.Store(\"Transpose_2:0\", tmp1)\n");

  kernel = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Transpose_2:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_3:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, InvalidTransposeLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"16", "32", "1"});
    auto abs0 = es::Abs(data0);
    abs0.SetSymbolShape({"16", "32", "1"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT64, {3}, std::vector<int64_t>{0, 2, 1});
    auto transpose = es::Transpose(abs0, perms);
    transpose.SetSymbolShape({"16", "1", "32"});
    auto abs1 = es::Abs(transpose);
    abs1.SetSymbolShape({"16", "1", "32"});
    es_graph_->SetOutput(abs1, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto abs0 = cg->FindNode("Abs_0");
  auto transpose = cg->FindNode("Transpose_2");
  auto abs = cg->FindNode("Abs_3");
  ASSERT_NE(abs0, nullptr);
  ASSERT_NE(transpose, nullptr);
  ASSERT_NE(abs, nullptr);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(abs0->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_0:0\", tmp1)\n");

  kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Abs_0:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 2)\n"
            "tmp2 = ops.Store(\"Transpose_2:0\", tmp1)\n");

  kernel = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Transpose_2:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_3:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, InvalidTransposeLowering1) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"1", "32", "64", "128"});
    auto abs0 = es::Abs(data0);
    abs0.SetSymbolShape({"1", "32", "64", "128"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT64, {4}, std::vector<int64_t>{1, 2, 0, 3});
    auto transpose = es::Transpose(abs0, perms);
    transpose.SetSymbolShape({"32", "64", "1", "128"});
    auto abs1 = es::Abs(transpose);
    abs1.SetSymbolShape({"32", "64", "1", "128"});
    es_graph_->SetOutput(abs1, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto abs0 = cg->FindNode("Abs_0");
  auto transpose = cg->FindNode("Transpose_2");
  auto abs = cg->FindNode("Abs_3");
  ASSERT_NE(abs0, nullptr);
  ASSERT_NE(transpose, nullptr);
  ASSERT_NE(abs, nullptr);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(abs0->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_0:0\", tmp1)\n");

  kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Abs_0:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 0)\n"
            "tmp2 = ops.Store(\"Transpose_2:0\", tmp1)\n");

  kernel = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Transpose_2:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_3:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, InvalidTransposeLowering2) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"32", "1", "1"});
    auto abs0 = es::Abs(data0);
    abs0.SetSymbolShape({"32", "1", "1"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT64, {3}, std::vector<int64_t>{2, 1, 0});
    auto transpose = es::Transpose(abs0, perms);
    transpose.SetSymbolShape({"1", "1", "32"});
    auto abs1 = es::Abs(transpose);
    abs1.SetSymbolShape({"1", "1", "32"});
    es_graph_->SetOutput(abs1, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto abs0 = cg->FindNode("Abs_0");
  auto transpose = cg->FindNode("Transpose_2");
  auto abs = cg->FindNode("Abs_3");
  ASSERT_NE(abs0, nullptr);
  ASSERT_NE(transpose, nullptr);
  ASSERT_NE(abs, nullptr);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(abs0->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_0:0\", tmp1)\n");

  kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Abs_0:0\")\n"
            "tmp1 = ops.Squeeze(tmp0, 2)\n"
            "tmp2 = ops.Squeeze(tmp1, 1)\n"
            "tmp3 = ops.Store(\"Transpose_2:0\", tmp2)\n");

  kernel = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"Transpose_2:0\")\n"
            "tmp1 = ops.Abs(tmp0)\n"
            "tmp2 = ops.Store(\"Abs_3:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, TransposeLoweringPerm10) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"16", "32"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {2}, std::vector<int32_t>{1, 0});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"32", "16"});
    es_graph_->SetOutput(transpose, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(transpose), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Permute(tmp0, \"[d0, d1]->[d1, d0]\")\n"
            "tmp2 = ops.Store(\"Transpose_1:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, TransposeLoweringPerm0132) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"16", "32", "64", "128"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {4}, std::vector<int32_t>{0, 1, 3, 2});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"16", "32", "128", "64"});
    es_graph_->SetOutput(transpose, 0);
  }();
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);

  ASSERT_EQ(LoweringManager::Lowering(transpose), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Permute(tmp0, \"[d0, d1, d2, d3]->[d0, d1, d3, d2]\")\n"
            "tmp2 = ops.Store(\"Transpose_1:0\", tmp1)\n");
  ge::autofuse::AutoFuseConfig::MutableConfig().MutableLoweringConfig().experimental_lowering_transpose = false;
}

TEST_F(LoopNodeLoweringUT, TransposeLoweringDtypeNotSupport) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "data0", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2", "s3"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {4}, std::vector<int32_t>{0, 1, 3, 2});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"s0", "s1", "s3", "s2"});
    es_graph_->SetOutput(transpose, 0);
  }();
  setenv("ENABLE_LOWER_TRANSPOSE", "true", 1);
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto data0 = cg->FindNode("data0");
  ASSERT_NE(data0, nullptr);
  auto input0_desc = data0->GetOpDesc()->MutableOutputDesc(0);
  input0_desc->SetDataType(DT_INT4);
  input0_desc->SetOriginDataType(DT_INT4);

  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);

  ASSERT_NE(LoweringManager::Lowering(transpose), GRAPH_SUCCESS);
  unsetenv("ENABLE_LOWER_TRANSPOSE");
}

TEST_F(LoopNodeLoweringUT, FusedMulAddNLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1"});
    auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
    data1.SetSymbolShape({"s0", "s1"});
    auto data2 = es_graph_->CreateInput(2, "data2", nullptr);
    data2.SetSymbolShape({"s0", "s1"});
    auto fused_mul_addn = es::FusedMulAddN(data0, data1, data2);
    fused_mul_addn.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(fused_mul_addn, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto fused_mul_addn = cg->FindNode("FusedMulAddN_0");
  ASSERT_NE(fused_mul_addn, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(fused_mul_addn->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data1:0\")\n"
            "tmp2 = ops.Load(\"data2:0\")\n"
            "tmp3 = ops.Mul(tmp0, tmp2)\n"
            "tmp4 = ops.Add(tmp3, tmp1)\n"
            "tmp5 = ops.Store(\"FusedMulAddN_0:0\", tmp4)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringDTypeUnsupported) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s1", "s2"});
    auto abs = es::Abs(data0);
    abs.SetSymbolShape({"s1", "s2"});
    es_graph_->SetOutput(abs, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto data0 = cg->FindNode("data0");
  ASSERT_NE(data0, nullptr);
  auto input0_desc = data0->GetOpDesc()->MutableOutputDesc(0);
  input0_desc->SetDataType(DT_INT64);
  input0_desc->SetOriginDataType(DT_INT64);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto abs = cg->FindNode("Abs_0");
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_EQ(asc_kernel.IsExternKernel(), true);
}

TEST_F(LoopNodeLoweringUT, LoweringLoadSupportAbsUnsupported) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s1", "s2"});
    auto abs = es::Abs(data0);
    abs.SetSymbolShape({"s1", "s2"});
    es_graph_->SetOutput(abs, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);

  auto data0 = cg->FindNode("data0");
  ASSERT_NE(data0, nullptr);
  auto input0_desc = data0->GetOpDesc()->MutableOutputDesc(0);
  input0_desc->SetDataType(DT_INT16);
  input0_desc->SetOriginDataType(DT_INT16);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto abs = cg->FindNode("Abs_0");
  loop::KernelBox asc_kernel = ge::loop::GetKernelBox(abs->GetOutDataAnchor(0));
  ASSERT_EQ(asc_kernel.IsExternKernel(), true);
}

TEST_F(LoopNodeLoweringUT, LoweringTileToSingleConcat) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "2"});
    auto multiples = es_graph_->CreateVector({1, 2});
    multiples.SetSymbolShape({"2"});
    auto tile = es::Tile(data0, multiples);
    tile.SetSymbolShape({"s0", "4"});
    es_graph_->SetOutput(tile, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto tile = cg->FindNode("Tile_1");
  ASSERT_NE(tile, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);

  auto kernel = ge::loop::GetKernelBox(tile->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.StoreConcat(\"Tile_1:0\", [tmp0, tmp1], concat_dim=1)\n");
}

TEST_F(LoopNodeLoweringUT, L2LossLowering) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1"});
    auto l2_loss = es::L2Loss(data0);
    l2_loss.SetSymbolShape({});
    es_graph_->SetOutput(l2_loss, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto l2_loss = cg->FindNode("L2Loss_0");
  ASSERT_NE(l2_loss, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(l2_loss->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.Mul(tmp1, tmp1)\n"
            "tmp3 = ops.Scalar(\"DT_FLOAT(0.5)\")\n"
            "tmp4 = ops.Broadcast(tmp3, \"[]->[d0, d1]\")\n"
            "tmp5 = ops.Mul(tmp2, tmp4)\n"
            "tmp6 = ops.StoreReduction(\"L2Loss_0:0\", ops.Sum(tmp5, \"[d0, d1]->[]\"))\n");
}

TEST_F(LoopNodeLoweringUT, BNInferenceLowering) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2", "s3"});
    auto mean = es_graph_->CreateInput(1, "mean", nullptr);
    mean.SetSymbolShape({"s3"});
    auto variance = es_graph_->CreateInput(2, "variance", nullptr);
    variance.SetSymbolShape({"s3"});
    auto bninferenced = es::BNInferenceD(x, mean, variance);
    bninferenced.SetSymbolShape({"s0", "s1", "s2", "s3"});
    es_graph_->SetOutput(bninferenced, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("BNInferenceD_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Load(\"mean:0\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp3 = ops.Load(\"variance:0\")\n"
            "tmp4 = ops.Broadcast(tmp3, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp5 = ops.Add(tmp0, tmp2)\n"
            "tmp6 = ops.Mul(tmp4, tmp5)\n"
            "tmp7 = ops.Store(\"BNInferenceD_0:0\", tmp6)\n");
}

TEST_F(LoopNodeLoweringUT, BNInferenceLowering1) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2", "s3"});
    auto mean = es_graph_->CreateInput(1, "mean", nullptr);
    mean.SetSymbolShape({"s3"});
    auto variance = es_graph_->CreateInput(2, "variance", nullptr);
    variance.SetSymbolShape({"s3"});
    auto scale = es_graph_->CreateInput(3, "scale", nullptr);
    scale.SetSymbolShape({"s3"});
    auto bninferenced = es::BNInferenceD(x, mean, variance, scale);
    bninferenced.SetSymbolShape({"s0", "s1", "s2", "s3"});
    es_graph_->SetOutput(bninferenced, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("BNInferenceD_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Load(\"mean:0\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp3 = ops.Load(\"variance:0\")\n"
            "tmp4 = ops.Broadcast(tmp3, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp5 = ops.Load(\"scale:0\")\n"
            "tmp6 = ops.Broadcast(tmp5, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp7 = ops.Add(tmp0, tmp2)\n"
            "tmp8 = ops.Mul(tmp4, tmp7)\n"
            "tmp9 = ops.Mul(tmp8, tmp6)\n"
            "tmp10 = ops.Store(\"BNInferenceD_0:0\", tmp9)\n");
}

TEST_F(LoopNodeLoweringUT, BNInferenceLowering2) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2", "s3"});
    auto mean = es_graph_->CreateInput(1, "mean", nullptr);
    mean.SetSymbolShape({"s3"});
    auto variance = es_graph_->CreateInput(2, "variance", nullptr);
    variance.SetSymbolShape({"s3"});
    auto scale = es_graph_->CreateInput(3, "scale", nullptr);
    scale.SetSymbolShape({"s3"});
    auto b = es_graph_->CreateInput(4, "b", nullptr);
    b.SetSymbolShape({"s3"});
    auto bninferenced = es::BNInferenceD(x, mean, variance, scale, b);
    bninferenced.SetSymbolShape({"s0", "s1", "s2", "s3"});
    es_graph_->SetOutput(bninferenced, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("BNInferenceD_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"x:0\")\n"
            "tmp1 = ops.Load(\"mean:0\")\n"
            "tmp2 = ops.Broadcast(tmp1, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp3 = ops.Load(\"variance:0\")\n"
            "tmp4 = ops.Broadcast(tmp3, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp5 = ops.Load(\"scale:0\")\n"
            "tmp6 = ops.Broadcast(tmp5, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp7 = ops.Load(\"b:0\")\n"
            "tmp8 = ops.Broadcast(tmp7, \"[d3]->[d0, d1, d2, d3]\")\n"
            "tmp9 = ops.Add(tmp0, tmp2)\n"
            "tmp10 = ops.Mul(tmp4, tmp9)\n"
            "tmp11 = ops.Mul(tmp10, tmp6)\n"
            "tmp12 = ops.Add(tmp11, tmp8)\n"
            "tmp13 = ops.Store(\"BNInferenceD_0:0\", tmp12)\n");
}

TEST_F(LoopNodeLoweringUT, SimpleClipByValueConstScalar) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"28", "28"});
    auto min = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{1.0});
    min.SetSymbolShape({});
    auto max = CreateConst(*es_graph_, ge::DT_FLOAT, {}, std::vector<float>{2.0});
    max.SetSymbolShape({});
    auto expanddims = es::ClipByValue(data0, min, max);
    expanddims.SetSymbolShape({"28", "28"});
    es_graph_->SetOutput(expanddims, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("ClipByValue_2");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());

  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Scalar(\"DT_FLOAT(1.00000000000000000000e+00)\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 0)\n"
            "tmp2 = ops.Unsqueeze(tmp1, 1)\n"
            "tmp3 = ops.Scalar(\"DT_FLOAT(2.00000000000000000000e+00)\")\n"
            "tmp4 = ops.Unsqueeze(tmp3, 0)\n"
            "tmp5 = ops.Unsqueeze(tmp4, 1)\n"
            "tmp6 = ops.Broadcast(tmp2, \"[1, 1]->[d0, d1]\")\n"
            "tmp7 = ops.Broadcast(tmp5, \"[1, 1]->[d0, d1]\")\n"
            "tmp8 = ops.Load(\"data0:0\")\n"
            "tmp9 = ops.Minimum(tmp8, tmp7)\n"
            "tmp10 = ops.Maximum(tmp9, tmp6)\n"
            "tmp11 = ops.Store(\"ClipByValue_2:0\", tmp10)\n");
}

TEST_F(LoopNodeLoweringUT, ClipByValueWithTensorInput) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"2", "28"});
    auto min = es_graph_->CreateInput(1, "data1", nullptr);
    min.SetSymbolShape({"28"});
    auto max = es_graph_->CreateInput(2, "data2", nullptr);
    max.SetSymbolShape({"28"});
    auto expanddims = es::ClipByValue(data0, min, max);
    expanddims.SetSymbolShape({"2", "28"});
    es_graph_->SetOutput(expanddims, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("ClipByValue_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());

  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data1:0\")\n"
            "tmp1 = ops.Unsqueeze(tmp0, 0)\n"
            "tmp2 = ops.Load(\"data2:0\")\n"
            "tmp3 = ops.Unsqueeze(tmp2, 0)\n"
            "tmp4 = ops.Broadcast(tmp1, \"[1, d1]->[d0, d1]\")\n"
            "tmp5 = ops.Broadcast(tmp3, \"[1, d1]->[d0, d1]\")\n"
            "tmp6 = ops.Load(\"data0:0\")\n"
            "tmp7 = ops.Minimum(tmp6, tmp5)\n"
            "tmp8 = ops.Maximum(tmp7, tmp4)\n"
            "tmp9 = ops.Store(\"ClipByValue_0:0\", tmp8)\n");
}

#define TEST_F_LOWER_INST1(BACKENDOP, OP)                           \
  TEST_F(LoopNodeLoweringUT, Lowering##OP) {                        \
    [this]() {                                                      \
      auto data0 = es_graph_->CreateInput(0, "data0", nullptr);     \
      data0.SetSymbolShape({"s0", "s1", "s2"});                     \
      auto tmp = es::OP(data0);                                     \
      tmp.SetSymbolShape({"s0", "s1", "s2"});                       \
      es_graph_->SetOutput(tmp, 0);                                 \
    }();                                                            \
                                                                    \
    auto graph = es_graph_->Build();                                \
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);                \
    auto tmp = cg->FindNode(#OP "_0");                              \
    ASSERT_NE(tmp, nullptr);                                        \
    for (auto &node : cg->GetAllNodes()) {                          \
      ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);    \
    }                                                               \
    auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0)); \
    ASSERT_TRUE(kernel.IsRealizedPersistent());                     \
    ASSERT_FALSE(kernel.IsExternKernel());                          \
    EXPECT_EQ(kernel.Readable(),                                    \
              "tmp0 = ops.Load(\"data0:0\")\n"                      \
              "tmp1 = ops." #BACKENDOP                              \
              "(tmp0)\n"                                            \
              "tmp2 = ops.Store(\"" #OP "_0:0\", tmp1)\n");         \
  }

#define TEST_F_LOWER_INST2(BACKENDOP, OP)                           \
  TEST_F(LoopNodeLoweringUT, Lowering##OP) {                        \
    [this]() {                                                      \
      auto data0 = es_graph_->CreateInput(0, "data0", nullptr);     \
      data0.SetSymbolShape({"s0", "s1", "s2"});                     \
      auto data1 = es_graph_->CreateInput(1, "data1", nullptr);     \
      data1.SetSymbolShape({"s0", "s1", "s2"});                     \
      auto tmp = es::OP(data0, data1);                              \
      tmp.SetSymbolShape({"s0", "s1", "s2"});                       \
      es_graph_->SetOutput(tmp, 0);                                 \
    }();                                                            \
                                                                    \
    auto graph = es_graph_->Build();                                \
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);                \
    auto tmp = cg->FindNode(#OP "_0");                              \
    ASSERT_NE(tmp, nullptr);                                        \
    for (auto &node : cg->GetAllNodes()) {                          \
      ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);    \
    }                                                               \
    auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0)); \
    ASSERT_TRUE(kernel.IsRealizedPersistent());                     \
    ASSERT_FALSE(kernel.IsExternKernel());                          \
    EXPECT_EQ(kernel.Readable(),                                    \
              "tmp0 = ops.Load(\"data0:0\")\n"                      \
              "tmp1 = ops.Load(\"data1:0\")\n"                      \
              "tmp2 = ops." #BACKENDOP                              \
              "(tmp0, tmp1)\n"                                      \
              "tmp3 = ops.Store(\"" #OP "_0:0\", tmp2)\n");         \
  }

#define TEST_F_LOWER_INST3(BACKENDOP, OP)                           \
  TEST_F(LoopNodeLoweringUT, Lowering##OP) {                        \
    [this]() {                                                      \
      auto data0 = es_graph_->CreateInput(0, "data0", nullptr);     \
      data0.SetSymbolShape({"s0", "s1", "s2"});                     \
      auto data1 = es_graph_->CreateInput(1, "data1", nullptr);     \
      data1.SetSymbolShape({"s0", "s1", "s2"});                     \
      auto data2 = es_graph_->CreateInput(2, "data2", nullptr);     \
      data2.SetSymbolShape({"s0", "s1", "s2"});                     \
      auto tmp = es::OP(data0, data1, data2);                       \
      tmp.SetSymbolShape({"s0", "s1", "s2"});                       \
      es_graph_->SetOutput(tmp, 0);                                 \
    }();                                                            \
                                                                    \
    auto graph = es_graph_->Build();                                \
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);                \
    auto tmp = cg->FindNode(#OP "_0");                              \
    ASSERT_NE(tmp, nullptr);                                        \
    for (auto &node : cg->GetAllNodes()) {                          \
      ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);    \
    }                                                               \
    auto kernel = ge::loop::GetKernelBox(tmp->GetOutDataAnchor(0)); \
    ASSERT_TRUE(kernel.IsRealizedPersistent());                     \
    ASSERT_FALSE(kernel.IsExternKernel());                          \
    EXPECT_EQ(kernel.Readable(),                                    \
              "tmp0 = ops.Load(\"data0:0\")\n"                      \
              "tmp1 = ops.Load(\"data1:0\")\n"                      \
              "tmp2 = ops.Load(\"data2:0\")\n"                      \
              "tmp3 = ops." #BACKENDOP                              \
              "(tmp0, tmp1, tmp2)\n"                                \
              "tmp4 = ops.Store(\"" #OP "_0:0\", tmp3)\n");         \
  }

#define TEST_F_LOWER_REDUCE(BACKENDOP, OP)                                                                           \
  TEST_F(LoopNodeLoweringUT, Lowering##OP) {                                                                         \
    [this]() {                                                                                                       \
      auto data0 = es_graph_->CreateInput(0, "data0", nullptr);                                                      \
      data0.SetSymbolShape({"s0", "s1", "s2"});                                                                      \
      auto reduce = es::OP(data0, {1}, false);                                                                       \
      reduce.SetSymbolShape({"s0", "s2"});                                                                           \
      es_graph_->SetOutput(reduce, 0);                                                                               \
    }();                                                                                                             \
                                                                                                                     \
    auto graph = es_graph_->Build();                                                                                 \
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);                                                                 \
    auto reduce = cg->FindNode(#OP "_0");                                                                            \
    ASSERT_NE(reduce, nullptr);                                                                                      \
    for (auto &node : cg->GetAllNodes()) {                                                                           \
      ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);                                                     \
    }                                                                                                                \
    auto kernel = ge::loop::GetKernelBox(reduce->GetOutDataAnchor(0));                                               \
    ASSERT_FALSE(kernel.IsExternKernel());                                                                           \
    EXPECT_EQ(kernel.Readable(),                                                                                     \
              "tmp0 = ops.Load(\"data0:0\")\n"                                                                       \
              "tmp1 = ops.StoreReduction(\"" #OP "_0:0\", ops." #BACKENDOP "(tmp0, \"[d0, d1, d2]->[d0, d2]\"))\n"); \
  }

TEST_F_LOWER_INST1(Abs, Abs)
TEST_F_LOWER_INST1(Erf, Erf)
TEST_F_LOWER_INST1(Exp, Exp)
TEST_F_LOWER_INST1(IsFinite, IsFinite)
TEST_F_LOWER_INST1(IsNan, IsNan)
TEST_F_LOWER_INST1(LogicalNot, LogicalNot)
TEST_F_LOWER_INST1(Neg, Neg)
TEST_F_LOWER_INST1(Reciprocal, Reciprocal)
TEST_F_LOWER_INST1(Relu, Relu)
TEST_F_LOWER_INST1(Rsqrt, Rsqrt)
TEST_F_LOWER_INST1(Sigmoid, Sigmoid)
TEST_F_LOWER_INST1(Sign, Sign)
TEST_F_LOWER_INST1(Sqrt, Sqrt)
TEST_F_LOWER_INST1(Tanh, Tanh)
TEST_F_LOWER_INST1(Gelu, Gelu)

TEST_F(LoopNodeLoweringUT, LoweringSwishWithScale) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto swish = es::Swish(data0, 2.0f);
    swish.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(swish, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto swish = cg->FindNode("Swish_0");
  ASSERT_NE(swish, nullptr);
  ASSERT_EQ(LoweringManager::Lowering(swish), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(swish->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT(2.0000000)\")\n"
            "tmp3 = ops.Broadcast(tmp2, \"[]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Mul(tmp1, tmp3)\n"
            "tmp5 = ops.Sigmoid(tmp4)\n"
            "tmp6 = ops.Mul(tmp1, tmp5)\n"
            "tmp7 = ops.Store(\"Swish_0:0\", tmp6)\n");
}

TEST_F(LoopNodeLoweringUT, LoweringSwishWithDefaultScale) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto swish = es::Swish(data0);
    swish.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(swish, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto swish = cg->FindNode("Swish_0");
  ASSERT_NE(swish, nullptr);
  ASSERT_EQ(LoweringManager::Lowering(swish), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(swish->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Load(\"data0:0\")\n"
            "tmp2 = ops.Sigmoid(tmp1)\n"
            "tmp3 = ops.Mul(tmp1, tmp2)\n"
            "tmp4 = ops.Store(\"Swish_0:0\", tmp3)\n");
}

TEST_F_LOWER_INST2(Add, Add)
TEST_F_LOWER_INST2(Div, Div)
TEST_F_LOWER_INST2(Eq, Equal)
TEST_F_LOWER_INST2(Ge, GreaterEqual)
TEST_F_LOWER_INST2(Gt, Greater)
TEST_F_LOWER_INST2(Le, LessEqual)
TEST_F_LOWER_INST2(Lt, Less)
TEST_F_LOWER_INST2(LogicalAnd, LogicalAnd)
TEST_F_LOWER_INST2(LogicalOr, LogicalOr)
TEST_F_LOWER_INST2(Maximum, Maximum)
TEST_F_LOWER_INST2(Minimum, Minimum)
TEST_F_LOWER_INST2(Mul, Mul)
TEST_F_LOWER_INST2(Ne, NotEqual)
TEST_F_LOWER_INST2(Pow, Pow)
TEST_F_LOWER_INST2(Sub, Sub)
TEST_F_LOWER_INST2(TrueDiv, RealDiv)
TEST_F_LOWER_INST2(FloorDiv, FloorDiv)

TEST_F_LOWER_REDUCE(Sum, ReduceSumD)
TEST_F_LOWER_REDUCE(Max, ReduceMaxD)
TEST_F_LOWER_REDUCE(Mean, ReduceMeanD)
TEST_F_LOWER_REDUCE(Min, ReduceMinD)
TEST_F_LOWER_REDUCE(Prod, ReduceProdD)

TEST_F(LoopNodeLoweringUT, AscendQuantLowering) {
  const ScopedAutofusePlatform platform("3510");
  ASSERT_EQ(platform.Status(), GRAPH_SUCCESS);
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1", "s2"});
    auto quant = es::AscendQuant(data0, 0.02f, 0.9f);
    quant.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(quant, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto data = cg->FindNode("data0");
  ASSERT_NE(data, nullptr);
  data->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_FLOAT16);
  data->GetOpDesc()->MutableOutputDesc(0)->SetOriginDataType(DT_FLOAT16);
  auto node = cg->FindNode("AscendQuant_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Scalar(\"DT_FLOAT16(0.01999999955296516418)\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT16(0.89999997615814208984)\")\n"
            "tmp3 = ops.Broadcast(tmp1, \"[]->[d0, d1, d2]\")\n"
            "tmp4 = ops.Broadcast(tmp2, \"[]->[d0, d1, d2]\")\n"
            "tmp5 = ops.Mul(tmp0, tmp3)\n"
            "tmp6 = ops.Add(tmp5, tmp4)\n"
            "tmp7 = ops.Round(tmp6)\n"
            "tmp8 = ops.Cast(tmp7, DT_INT8)\n"
            "tmp9 = ops.Store(\"AscendQuant_0:0\", tmp8)\n");
}

TEST_F(LoopNodeLoweringUT, AscendQuantLoweringSqrtMode) {
  const ScopedAutofusePlatform platform("3510");
  ASSERT_EQ(platform.Status(), GRAPH_SUCCESS);
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1"});
    auto quant = es::AscendQuant(data0, 4.0f, 1.0f, true);
    quant.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(quant, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto data = cg->FindNode("data0");
  ASSERT_NE(data, nullptr);
  data->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_FLOAT16);
  data->GetOpDesc()->MutableOutputDesc(0)->SetOriginDataType(DT_FLOAT16);
  auto node = cg->FindNode("AscendQuant_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Scalar(\"DT_FLOAT16(2.00000000000000000000)\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT16(1.00000000000000000000)\")\n"
            "tmp3 = ops.Broadcast(tmp1, \"[]->[d0, d1]\")\n"
            "tmp4 = ops.Broadcast(tmp2, \"[]->[d0, d1]\")\n"
            "tmp5 = ops.Mul(tmp0, tmp3)\n"
            "tmp6 = ops.Add(tmp5, tmp4)\n"
            "tmp7 = ops.Round(tmp6)\n"
            "tmp8 = ops.Cast(tmp7, DT_INT8)\n"
            "tmp9 = ops.Store(\"AscendQuant_0:0\", tmp8)\n");
}

TEST_F(LoopNodeLoweringUT, AscendQuantLoweringNonDefaultRoundMode) {
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1"});
    auto quant = es::AscendQuant(data0, 0.02f, 0.9f, false, "Floor");
    quant.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(quant, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("AscendQuant_0");
  ASSERT_NE(node, nullptr);

  ASSERT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, AscendQuantLoweringDstTypeFloat16) {
  const ScopedAutofusePlatform platform("3510");
  ASSERT_EQ(platform.Status(), GRAPH_SUCCESS);
  [this]() {
    auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
    data0.SetSymbolShape({"s0", "s1"});
    auto quant = es::AscendQuant(data0, 0.02f, 0.9f, false, "Round", static_cast<int64_t>(ge::DT_FLOAT16));
    quant.SetSymbolShape({"s0", "s1"});
    es_graph_->SetOutput(quant, 0);
  }();

  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto data = cg->FindNode("data0");
  ASSERT_NE(data, nullptr);
  data->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_FLOAT);
  data->GetOpDesc()->MutableOutputDesc(0)->SetOriginDataType(DT_FLOAT);
  auto node = cg->FindNode("AscendQuant_0");
  ASSERT_NE(node, nullptr);

  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  EXPECT_EQ(kernel.Readable(),
            "tmp0 = ops.Load(\"data0:0\")\n"
            "tmp1 = ops.Scalar(\"DT_FLOAT(0.01999999955296516418)\")\n"
            "tmp2 = ops.Scalar(\"DT_FLOAT(0.89999997615814208984)\")\n"
            "tmp3 = ops.Broadcast(tmp1, \"[]->[d0, d1]\")\n"
            "tmp4 = ops.Broadcast(tmp2, \"[]->[d0, d1]\")\n"
            "tmp5 = ops.Mul(tmp0, tmp3)\n"
            "tmp6 = ops.Add(tmp5, tmp4)\n"
            "tmp7 = ops.Round(tmp6)\n"
            "tmp8 = ops.Cast(tmp7, DT_FLOAT16)\n"
            "tmp9 = ops.Store(\"AscendQuant_0:0\", tmp8)\n");
}

class LoopInt64LogicalLoweringUT : public LoopNodeLoweringUT,
                                   public testing::WithParamInterface<std::tuple<bool, bool>> {};

TEST_P(LoopInt64LogicalLoweringUT, BroadcastLogicalCastDoesNotFallback) {
  const bool use_or = std::get<0>(GetParam());
  const std::vector<const char *> shape =
      std::get<1>(GetParam()) ? std::vector<const char *>{"s0", "s1", "s2"} : std::vector<const char *>{"2", "3", "5"};
  auto data0 = es_graph_->CreateInput(0, "data0", nullptr);
  auto data1 = es_graph_->CreateInput(1, "data1", nullptr);
  data0.SetSymbolShape({shape[0], "1", shape[2]});
  data1.SetSymbolShape(shape);
  auto logical = use_or ? es::LogicalOr(data0, data1) : es::LogicalAnd(data0, data1);
  logical.SetSymbolShape(shape);
  auto cast = es::Cast(logical, DT_INT64);
  cast.SetSymbolShape(shape);
  es_graph_->SetOutput(cast, 0);
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  ASSERT_NE(cg, nullptr);
  const std::string logical_type = use_or ? "LogicalOr" : "LogicalAnd";
  auto logical_node = cg->FindNode(logical_type + "_0");
  auto cast_node = cg->FindNode("Cast_1");
  ASSERT_NE(logical_node, nullptr);
  ASSERT_NE(cast_node, nullptr);
  for (const auto &node : logical_node->GetInDataNodes()) {
    node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_INT64);
    node->GetOpDesc()->MutableOutputDesc(0)->SetOriginDataType(DT_INT64);
  }
  for (size_t i = 0; i < 2U; ++i) {
    logical_node->GetOpDesc()->MutableInputDesc(i)->SetDataType(DT_INT64);
    logical_node->GetOpDesc()->MutableInputDesc(i)->SetOriginDataType(DT_INT64);
  }
  logical_node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_UINT8);
  logical_node->GetOpDesc()->MutableOutputDesc(0)->SetOriginDataType(DT_UINT8);
  cast_node->GetOpDesc()->MutableInputDesc(0)->SetDataType(DT_UINT8);
  cast_node->GetOpDesc()->MutableInputDesc(0)->SetOriginDataType(DT_UINT8);
  cast_node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_INT64);
  cast_node->GetOpDesc()->MutableOutputDesc(0)->SetOriginDataType(DT_INT64);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  const auto logical_kernel = loop::GetKernelBox(logical_node->GetOutDataAnchor(0));
  const auto cast_kernel = loop::GetKernelBox(cast_node->GetOutDataAnchor(0));
  ASSERT_FALSE(logical_kernel.IsExternKernel());
  ASSERT_FALSE(cast_kernel.IsExternKernel());
  EXPECT_NE(logical_kernel.Readable().find("ops.Broadcast("), std::string::npos);
  EXPECT_NE(logical_kernel.Readable().find("ops." + logical_type + "("), std::string::npos);
  // Fusion changes temporary numbering; verify the Cast operation and its destination type together.
  EXPECT_TRUE(std::regex_search(cast_kernel.Readable(), std::regex(R"(ops\.Cast\(tmp[0-9]+, DT_INT64\))")))
      << cast_kernel.Readable();
}

INSTANTIATE_TEST_SUITE_P(Int64, LoopInt64LogicalLoweringUT, testing::Combine(testing::Bool(), testing::Bool()));

class LoopLogicalBroadcastLoweringUT : public LoopNodeLoweringUT,
                                       public testing::WithParamInterface<std::tuple<int, int, bool>> {};

static const std::vector<std::vector<const char *>> kLogicalBroadcastXShapes = {{"s0", "1"},
                                                                                {"s0", "1"},
                                                                                {"s0", "s1"},
                                                                                {"s1"},
                                                                                {"s0", "1", "s2"},
                                                                                {"2", "1"},
                                                                                {"s1"},
                                                                                {"s0", "1", "s2"},
                                                                                {"1", "s1"},
                                                                                {"1", "1"},
                                                                                {"1", "s0", "1"},
                                                                                {"s0", "1", "1"},
                                                                                {"1", "1", "5155", "1"},
                                                                                {"1", "1", "1"}};
static const std::vector<std::vector<const char *>> kLogicalBroadcastYShapes = {{"1", "s1"},
                                                                                {"s0", "s1"},
                                                                                {"s0", "s1"},
                                                                                {"s0", "1"},
                                                                                {"s0", "s1", "s2"},
                                                                                {"1", "3"},
                                                                                {"1", "s1"},
                                                                                {"1", "s1", "s2"},
                                                                                {"s0", "1"},
                                                                                {"s0", "s1"},
                                                                                {"1", "1", "s1"},
                                                                                {"1", "1", "s1"},
                                                                                {"1", "1", "1", "5155"},
                                                                                {"1", "1", "s1"}};
static const std::vector<std::vector<const char *>> kLogicalBroadcastOutShapes = {{"s0", "s1"},
                                                                                  {"s0", "s1"},
                                                                                  {"s0", "s1"},
                                                                                  {"s0", "s1"},
                                                                                  {"s0", "s1", "s2"},
                                                                                  {"2", "3"},
                                                                                  {"1", "s1"},
                                                                                  {"s0", "s1", "s2"},
                                                                                  {"s0", "s1"},
                                                                                  {"s0", "s1"},
                                                                                  {"1", "s0", "s1"},
                                                                                  {"s0", "1", "s1"},
                                                                                  {"1", "1", "5155", "5155"},
                                                                                  {"1", "1", "s1"}};

TEST_P(LoopLogicalBroadcastLoweringUT, FallsBackOnlyForComplementary2DBroadcast) {
  const int op_case = std::get<0>(GetParam());
  const int shape_case = std::get<1>(GetParam());
  const bool target_dtype = std::get<2>(GetParam());
  auto x = es_graph_->CreateInput(0, "x", nullptr);
  auto y = es_graph_->CreateInput(1, "y", nullptr);
  x.SetSymbolShape(kLogicalBroadcastXShapes[shape_case]);
  y.SetSymbolShape(kLogicalBroadcastYShapes[shape_case]);
  auto logical = op_case == 0 ? es::LogicalAnd(x, y) : (op_case == 1 ? es::LogicalOr(x, y) : es::Equal(x, y));
  logical.SetSymbolShape(kLogicalBroadcastOutShapes[shape_case]);
  es_graph_->SetOutput(logical, 0);
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  ASSERT_NE(cg, nullptr);
  auto node = cg->FindFirstNodeMatchType(op_case == 0 ? "LogicalAnd" : (op_case == 1 ? "LogicalOr" : "Equal"));
  ASSERT_NE(node, nullptr);
  const auto input_dtype = op_case == 2 ? (target_dtype ? DT_INT32 : DT_FLOAT) : (target_dtype ? DT_BOOL : DT_INT64);
  for (const auto &input : node->GetInDataNodes()) {
    input->GetOpDesc()->MutableOutputDesc(0)->SetDataType(input_dtype);
  }
  node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_UINT8);
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
  const bool complementary = shape_case == 0 || shape_case == 3 || shape_case == 5 || shape_case == 8 ||
                             shape_case == 10 || shape_case == 11 || shape_case == 12;
  EXPECT_EQ(kernel.IsExternKernel(), target_dtype && complementary);
}

INSTANTIATE_TEST_SUITE_P(LogicalBroadcast, LoopLogicalBroadcastLoweringUT,
                         testing::Combine(testing::Range(0, 3), testing::Range(0, 14), testing::Bool()));

TEST_F(LoopNodeLoweringUT, LoweringLogSoftmaxV2DtypeAndAxes) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  [this]() {
    auto x = es_graph_->CreateInput(0, "logits", nullptr);
    x.SetSymbolShape({"2", "3", "4"});
    auto y = es::LogSoftmaxV2(x, {-2, -1});
    y.SetSymbolShape({"2", "3", "4"});
    es_graph_->SetOutput(y, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("LogSoftmaxV2_0");
  ASSERT_NE(node, nullptr);
  auto source = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  ASSERT_NE(source, nullptr);
  auto input_desc = source->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(source->GetIdx());
  auto output_desc = node->GetOpDesc()->MutableOutputDesc(0);
  ASSERT_NE(input_desc, nullptr);
  ASSERT_NE(output_desc, nullptr);
  for (const auto dtype : {DT_FLOAT, DT_FLOAT16, DT_BF16, DT_DOUBLE}) {
    input_desc->SetDataType(dtype);
    output_desc->SetDataType(dtype);
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
    EXPECT_EQ(kernel.IsSupport(), dtype != DT_DOUBLE);
    const auto readable = kernel.Readable();
    EXPECT_NE(readable.find("ops.Max"), string::npos);
    EXPECT_NE(readable.find("ops.Exp"), string::npos);
    EXPECT_NE(readable.find("ops.Sum"), string::npos);
    EXPECT_NE(readable.find("ops.Ln"), string::npos);
    if (dtype == DT_FLOAT16 || dtype == DT_BF16) {
      EXPECT_NE(readable.find("ops.Cast"), string::npos);
    }
  }
  input_desc->SetDataType(DT_INT32);
  output_desc->SetDataType(DT_INT32);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  input_desc->SetDataType(DT_FLOAT16);
  output_desc->SetDataType(DT_FLOAT);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  input_desc->SetDataType(DT_FLOAT);
  ASSERT_TRUE(AttrUtils::SetListInt(node->GetOpDesc(), "axes", {1, -2}));
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  ASSERT_TRUE(AttrUtils::SetListInt(node->GetOpDesc(), "axes", {3}));
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, LoweringSoftmaxV2UnmatchedDynamicShapeRejected) {
  auto x = es_graph_->CreateInput(0, "logits", nullptr);
  x.SetSymbolShape({"s0", "s1"});
  auto y = es::SoftmaxV2(x, {-1});
  y.SetSymbolShape({"s0", "s2"});
  es_graph_->SetOutput(y, 0);
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("SoftmaxV2_0");
  ASSERT_NE(node, nullptr);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, LoweringLogSoftmaxV2DynamicShape) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  [this]() {
    auto x = es_graph_->CreateInput(0, "logits", nullptr);
    x.SetSymbolShape({"s0", "s1", "s2"});
    auto y = es::LogSoftmaxV2(x, {0, -1});
    y.SetSymbolShape({"s0", "s1", "s2"});
    es_graph_->SetOutput(y, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("LogSoftmaxV2_0");
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
  ASSERT_FALSE(kernel.IsExternKernel());
  ASSERT_TRUE(kernel.IsSupport());
  ASSERT_TRUE(kernel.IsReduction());
  const auto readable = kernel.Readable();
  EXPECT_NE(readable.find("ops.Max"), string::npos);
  EXPECT_NE(readable.find("ops.Sum"), string::npos);
  EXPECT_NE(readable.find("ops.Ln"), string::npos);
  EXPECT_NE(kernel.Realize<loop::AscOverrides>("dynamic_logsoftmax"), nullptr);
}

TEST_F(LoopNodeLoweringUT, LoweringLogSoftmaxV2UnmatchedDynamicShapeRejected) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "logits", nullptr);
    x.SetSymbolShape({"s0", "s1"});
    auto y = es::LogSoftmaxV2(x, {-1});
    y.SetSymbolShape({"s0", "s2"});
    es_graph_->SetOutput(y, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("LogSoftmaxV2_0");
  ASSERT_NE(node, nullptr);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}
TEST_F(LoopNodeLoweringUT, LayerNormMixedDtypeAndInvalidStatisticsDtype) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(2, "beta", nullptr);
    x.SetSymbolShape({"2", "4"});
    gamma.SetSymbolShape({"4"});
    beta.SetSymbolShape({"4"});
    auto norm = es::LayerNorm(x, gamma, beta, 1, 1, 0.001F);
    norm.y.SetSymbolShape({"2", "4"});
    norm.mean.SetSymbolShape({"2", "1"});
    norm.variance.SetSymbolShape({"2", "1"});
    es_graph_->SetOutput(norm.y, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("LayerNorm_0");
  ASSERT_NE(node, nullptr);
  auto input = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  ASSERT_NE(input, nullptr);
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  EXPECT_EQ(loop::GetKernelBox(node->GetOutDataAnchor(0)).Readable().find("ops.Cast"), string::npos);
  input->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(input->GetIdx())->SetDataType(DT_FLOAT16);
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  EXPECT_NE(loop::GetKernelBox(node->GetOutDataAnchor(0)).Readable().find("ops.Cast"), string::npos);
  node->GetOpDesc()->MutableOutputDesc(1)->SetDataType(DT_INT32);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}
TEST_F(LoopNodeLoweringUT, AddLayerNormMixedDtypeAndAdditionalOutput) {
  [this]() {
    auto x1 = es_graph_->CreateInput(0, "x1", nullptr);
    auto x2 = es_graph_->CreateInput(1, "x2", nullptr);
    auto gamma = es_graph_->CreateInput(2, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(3, "beta", nullptr);
    x1.SetSymbolShape({"2", "4"});
    x2.SetSymbolShape({"2", "4"});
    gamma.SetSymbolShape({"4"});
    beta.SetSymbolShape({"4"});
    auto norm = es::AddLayerNorm(x1, x2, gamma, beta, nullptr, 0.001F, false);
    norm.y.SetSymbolShape({"2", "4"});
    norm.mean.SetSymbolShape({"2", "1"});
    norm.rstd.SetSymbolShape({"2", "1"});
    norm.x.SetSymbolShape({"2", "4"});
    es_graph_->SetOutput(norm.y, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("AddLayerNorm_0");
  ASSERT_NE(node, nullptr);
  auto input = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  ASSERT_NE(input, nullptr);
  input->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(input->GetIdx())->SetDataType(DT_FLOAT16);
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  ASSERT_TRUE(AttrUtils::SetBool(node->GetOpDesc(), "additional_output", true));
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  ASSERT_TRUE(AttrUtils::SetBool(node->GetOpDesc(), "additional_output", false));
  node->GetOpDesc()->MutableOutputDesc(2)->SetDataType(DT_FLOAT16);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}
TEST_F(LoopNodeLoweringUT, AddLayerNormCastsOnlyLowPrecisionInputs) {
  [this]() {
    auto x1 = es_graph_->CreateInput(0, "x1", nullptr);
    auto x2 = es_graph_->CreateInput(1, "x2", nullptr);
    auto gamma = es_graph_->CreateInput(2, "gamma", nullptr);
    auto beta = es_graph_->CreateInput(3, "beta", nullptr);
    auto bias = es_graph_->CreateInput(4, "bias", nullptr);
    x1.SetSymbolShape({"2", "4"});
    x2.SetSymbolShape({"2", "4"});
    gamma.SetSymbolShape({"4"});
    beta.SetSymbolShape({"4"});
    bias.SetSymbolShape({"4"});
    auto norm = es::AddLayerNorm(x1, x2, gamma, beta, bias, 0.001F, false);
    norm.y.SetSymbolShape({"2", "4"});
    norm.mean.SetSymbolShape({"2", "1"});
    norm.rstd.SetSymbolShape({"2", "1"});
    norm.x.SetSymbolShape({"2", "4"});
    es_graph_->SetOutput(norm.y, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("AddLayerNorm_0");
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  EXPECT_EQ(loop::GetKernelBox(node->GetOutDataAnchor(0)).Readable().find("ops.Cast"), string::npos);
  for (int i = 0; i < 5; ++i) {
    auto source = node->GetInDataAnchor(i)->GetPeerOutAnchor();
    ASSERT_NE(source, nullptr);
    auto input_desc = source->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(source->GetIdx());
    ASSERT_NE(input_desc, nullptr);
    input_desc->SetDataType(DT_FLOAT16);
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
    std::set<const loop::LoopOp *> cast_ops;
    ASSERT_EQ(loop::LoopOp::Dfs(kernel.Var().Op().get(),
                                [&cast_ops](const loop::LoopOp *op) {
                                  if (op->Type() == "ops.Cast") {
                                    cast_ops.insert(op);
                                  }
                                  return GRAPH_SUCCESS;
                                }),
              GRAPH_SUCCESS);
    ASSERT_EQ(cast_ops.size(), 1U);
    const auto &cast_inputs = (*cast_ops.begin())->Inputs();
    ASSERT_EQ(cast_inputs.size(), 1U);
    EXPECT_NE(cast_inputs[0]->Readable().find(source->GetOwnerNode()->GetName()), string::npos);
    input_desc->SetDataType(DT_FLOAT);
  }
}
TEST_F(LoopNodeLoweringUT, LoweringRmsNormDynamicShapeAndDtypes) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  BuildDynamicRmsNorm();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("RmsNorm_0");
  ASSERT_NE(node, nullptr);
  auto x_src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  auto gamma_src = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  ASSERT_NE(x_src, nullptr);
  ASSERT_NE(gamma_src, nullptr);
  auto x_desc = x_src->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(x_src->GetIdx());
  auto gamma_desc = gamma_src->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(gamma_src->GetIdx());
  auto y_desc = node->GetOpDesc()->MutableOutputDesc(0);
  auto rstd_desc = node->GetOpDesc()->MutableOutputDesc(1);
  ASSERT_NE(x_desc, nullptr);
  ASSERT_NE(gamma_desc, nullptr);
  ASSERT_NE(y_desc, nullptr);
  ASSERT_NE(rstd_desc, nullptr);
  rstd_desc->SetDataType(DT_FLOAT);
  for (const auto dtype : {DT_FLOAT, DT_FLOAT16, DT_BF16}) {
    x_desc->SetDataType(dtype);
    gamma_desc->SetDataType(dtype);
    y_desc->SetDataType(dtype);
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
    ASSERT_FALSE(kernel.IsExternKernel());
    EXPECT_TRUE(kernel.IsSupport());
    EXPECT_TRUE(kernel.IsReduction());
    EXPECT_NE(kernel.Readable().find("ops.Mean"), string::npos);
    EXPECT_NE(kernel.Readable().find("ops.Rsqrt"), string::npos);
    EXPECT_NE(kernel.Realize<loop::AscOverrides>("dynamic_rmsnorm"), nullptr);
    if (dtype == DT_FLOAT) {
      EXPECT_EQ(kernel.Readable().find("ops.Cast"), string::npos);
    } else {
      EXPECT_NE(kernel.Readable().find("ops.Cast"), string::npos);
    }
  }
  rstd_desc->SetDataType(DT_FLOAT16);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  rstd_desc->SetDataType(DT_FLOAT);
  gamma_desc->SetDataType(DT_INT32);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, LoweringRmsNormRstdConsumerFallback) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    x.SetSymbolShape({"2", "4"});
    gamma.SetSymbolShape({"4"});
    auto norm = es::RmsNorm(x, gamma, 0.001F);
    norm.y.SetSymbolShape({"2", "4"});
    norm.rstd.SetSymbolShape({"2", "1"});
    auto consumer = es::Abs(norm.rstd);
    consumer.SetSymbolShape({"2", "1"});
    es_graph_->SetOutput(norm.y, 0);
    es_graph_->SetOutput(consumer, 1);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("RmsNorm_0");
  ASSERT_NE(node, nullptr);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, LoweringRmsNormRejectsUnprovenGammaShape) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    auto gamma = es_graph_->CreateInput(1, "gamma", nullptr);
    x.SetSymbolShape({"s0", "s1"});
    gamma.SetSymbolShape({"s2"});
    auto norm = es::RmsNorm(x, gamma, 0.001F);
    norm.y.SetSymbolShape({"s0", "s1"});
    norm.rstd.SetSymbolShape({"s0", "1"});
    es_graph_->SetOutput(norm.y, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("RmsNorm_0");
  ASSERT_NE(node, nullptr);
  node->GetOpDesc()->MutableOutputDesc(1)->SetDataType(DT_FLOAT);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}
TEST_F(LoopNodeLoweringUT, LoweringBatchNormDynamicShape) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  BuildDynamicBatchNorm();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("BatchNorm_0");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(AttrUtils::SetStr(node->GetOpDesc(), "data_format", "NCHW"));
  ASSERT_TRUE(AttrUtils::SetBool(node->GetOpDesc(), "is_training", false));
  auto x_desc = node->GetInDataAnchor(0)->GetPeerOutAnchor()->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(0);
  ASSERT_NO_FATAL_FAILURE(ExpectDynamicBatchNormInference(node, x_desc));
  x_desc->SetDataType(DT_FLOAT);
  node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_FLOAT);
  ASSERT_TRUE(AttrUtils::SetBool(node->GetOpDesc(), "is_training", true));
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  for (size_t i = 3U; i < 5U; ++i) {
    auto in = node->GetInDataAnchor(i);
    ASSERT_EQ(GraphUtils::RemoveEdge(in->GetPeerOutAnchor(), in), GRAPH_SUCCESS);
  }
  for (const auto dtype : {DT_FLOAT, DT_FLOAT16, DT_BF16}) {
    x_desc->SetDataType(dtype);
    node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(dtype);
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
    EXPECT_TRUE(kernel.IsSupport());
    EXPECT_TRUE(kernel.IsReduction());
    if (dtype == DT_BF16) {
      EXPECT_NE(kernel.Readable().find(", DT_FLOAT)"), string::npos);
      EXPECT_NE(kernel.Readable().find(", DT_BFLOAT16)"), string::npos);
    }
    EXPECT_NE(kernel.Realize<loop::AscOverrides>("dynamic_batchnorm_training"), nullptr);
  }
  auto scale_desc = node->GetInDataAnchor(1)->GetPeerOutAnchor()->GetOwnerNode()->GetOpDesc()->MutableOutputDesc(0);
  scale_desc->SetDataType(DT_FLOAT16);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, LoweringBatchNormStatisticsConsumerFallback) {
  auto x = es_graph_->CreateInput(0, "x", nullptr);
  auto scale = es_graph_->CreateInput(1, "scale", nullptr);
  auto offset = es_graph_->CreateInput(2, "offset", nullptr);
  auto mean = es_graph_->CreateInput(3, "mean", nullptr);
  auto variance = es_graph_->CreateInput(4, "variance", nullptr);
  x.SetSymbolShape({"2", "4", "4", "3"});
  for (auto *input : {&scale, &offset, &mean, &variance}) {
    input->SetSymbolShape({"3"});
  }
  auto norm = es::BatchNorm(x, scale, offset, mean, variance);
  norm.y.SetSymbolShape({"2", "4", "4", "3"});
  norm.batch_mean.SetSymbolShape({"3"});
  norm.batch_variance.SetSymbolShape({"3"});
  norm.reserve_space_1.SetSymbolShape({"3"});
  norm.reserve_space_2.SetSymbolShape({"3"});
  norm.reserve_space_3.SetSymbolShape({"1"});
  auto consumer = es::Abs(norm.batch_mean);
  consumer.SetSymbolShape({"3"});
  es_graph_->SetOutput(norm.y, 0);
  es_graph_->SetOutput(consumer, 1);
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("BatchNorm_0");
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(AttrUtils::SetStr(node->GetOpDesc(), "data_format", "NHWC"));
  ASSERT_TRUE(AttrUtils::SetBool(node->GetOpDesc(), "is_training", false));
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  const auto peers = node->GetOutDataAnchor(1)->GetPeerInDataAnchors();
  ASSERT_FALSE(peers.empty());
  ASSERT_EQ(GraphUtils::RemoveEdge(node->GetOutDataAnchor(1), *peers.begin()), GRAPH_SUCCESS);
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
  EXPECT_TRUE(kernel.IsSupport());
  EXPECT_NE(kernel.Realize<loop::AscOverrides>("static_batchnorm_inference"), nullptr);
}
TEST_F(LoopNodeLoweringUT, BNTrainingUpdateV3OutputsAndFallback) {
  auto x = es_graph_->CreateInput(0, "x", nullptr);
  auto sum = es_graph_->CreateInput(1, "sum", nullptr);
  auto square_sum = es_graph_->CreateInput(2, "square_sum", nullptr);
  auto scale = es_graph_->CreateInput(3, "scale", nullptr);
  auto offset = es_graph_->CreateInput(4, "offset", nullptr);
  x.SetSymbolShape({"2", "3", "4", "5"});
  for (auto *input : {&sum, &square_sum, &scale, &offset}) {
    input->SetSymbolShape({"3"});
  }
  auto result = es::BNTrainingUpdateV3(x, sum, square_sum, scale, offset, 0.001F);
  result.y.SetSymbolShape({"2", "3", "4", "5"});
  result.batch_mean.SetSymbolShape({"3"});
  result.batch_variance.SetSymbolShape({"3"});
  result.reserve_1.SetSymbolShape({"3"});
  result.reserve_2.SetSymbolShape({"3"});
  es_graph_->SetOutput(result.y, 0);
  es_graph_->SetOutput(result.batch_mean, 1);
  es_graph_->SetOutput(result.batch_variance, 2);
  es_graph_->SetOutput(result.reserve_1, 3);
  es_graph_->SetOutput(result.reserve_2, 4);
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("BNTrainingUpdateV3_0");
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  for (size_t i = 0; i < 5U; ++i) {
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(i));
    EXPECT_FALSE(kernel.IsExternKernel());
    EXPECT_TRUE(kernel.IsSupport());
  }
  EXPECT_NE(loop::GetKernelBox(node->GetOutDataAnchor(4)).Readable().find("ops.Sub"), string::npos);
  node->GetOpDesc()->MutableOutputDesc(4)->SetDataType(DT_INT32);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, BNTrainingUpdateV3DynamicShapeFallback) {
  auto x = es_graph_->CreateInput(0, "x", nullptr);
  auto sum = es_graph_->CreateInput(1, "sum", nullptr);
  auto square_sum = es_graph_->CreateInput(2, "square_sum", nullptr);
  auto scale = es_graph_->CreateInput(3, "scale", nullptr);
  auto offset = es_graph_->CreateInput(4, "offset", nullptr);
  x.SetSymbolShape({"s0", "3", "4", "5"});
  for (auto *input : {&sum, &square_sum, &scale, &offset}) {
    input->SetSymbolShape({"3"});
  }
  auto result = es::BNTrainingUpdateV3(x, sum, square_sum, scale, offset, 0.001F);
  result.y.SetSymbolShape({"s0", "3", "4", "5"});
  result.batch_mean.SetSymbolShape({"3"});
  result.batch_variance.SetSymbolShape({"3"});
  result.reserve_1.SetSymbolShape({"3"});
  result.reserve_2.SetSymbolShape({"3"});
  es_graph_->SetOutput(result.y, 0);
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindNode("BNTrainingUpdateV3_0");
  ASSERT_NE(node, nullptr);
  EXPECT_NE(LoweringManager::Lowering(node), GRAPH_SUCCESS);
}

TEST_F(LoopNodeLoweringUT, BatchNormSingletonReductionAxes) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  for (const auto &spatial : {std::string("1"), std::string("4"), std::string("s0")}) {
    es::Graph builder("batchnorm singleton");
    auto x = builder.CreateInput(0, "x", nullptr);
    auto scale = builder.CreateInput(1, "scale", nullptr);
    auto offset = builder.CreateInput(2, "offset", nullptr);
    auto mean = builder.CreateInput(3, "mean", nullptr);
    auto variance = builder.CreateInput(4, "variance", nullptr);
    x.SetSymbolShape({"1", "3", "1", spatial.c_str()});
    for (auto *input : {&scale, &offset, &mean, &variance}) {
      input->SetSymbolShape({"3"});
    }
    auto norm = es::BatchNorm(x, scale, offset, mean, variance);
    norm.y.SetSymbolShape({"1", "3", "1", spatial.c_str()});
    norm.batch_mean.SetSymbolShape({"3"});
    norm.batch_variance.SetSymbolShape({"3"});
    norm.reserve_space_1.SetSymbolShape({"3"});
    norm.reserve_space_2.SetSymbolShape({"3"});
    norm.reserve_space_3.SetSymbolShape({"1"});
    builder.SetOutput(norm.y, 0);
    auto graph = builder.Build();
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);
    auto node = cg->FindNode("BatchNorm_0");
    ASSERT_NE(node, nullptr);
    ASSERT_TRUE(AttrUtils::SetStr(node->GetOpDesc(), "data_format", "NCHW"));
    ASSERT_TRUE(AttrUtils::SetBool(node->GetOpDesc(), "is_training", true));
    for (size_t i = 3U; i < 5U; ++i) {
      auto in = node->GetInDataAnchor(i);
      ASSERT_EQ(GraphUtils::RemoveEdge(in->GetPeerOutAnchor(), in), GRAPH_SUCCESS);
    }
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
    ASSERT_TRUE(kernel.IsSupport());
    const auto readable = kernel.Readable();
    if (spatial == "1") {
      EXPECT_FALSE(kernel.IsReduction());
      EXPECT_EQ(readable.find("ops.Mean"), string::npos);
    } else {
      EXPECT_TRUE(kernel.IsReduction());
      EXPECT_NE(readable.find("dim=3"), string::npos);
    }
    EXPECT_NE(kernel.Realize<loop::AscOverrides>("batchnorm_singleton"), nullptr);
  }
}

TEST_F(LoopNodeLoweringUT, RmsNormSingletonReductionAxes) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  for (const auto &dim : {std::string("1"), std::string("4"), std::string("s0")}) {
    es::Graph builder("rmsnorm singleton");
    auto x = builder.CreateInput(0, "x", nullptr);
    auto gamma = builder.CreateInput(1, "gamma", nullptr);
    x.SetSymbolShape({"2", dim.c_str(), "1"});
    gamma.SetSymbolShape({dim.c_str(), "1"});
    auto norm = es::RmsNorm(x, gamma, 0.001F);
    norm.y.SetSymbolShape({"2", dim.c_str(), "1"});
    norm.rstd.SetSymbolShape({"2", "1", "1"});
    builder.SetOutput(norm.y, 0);
    auto graph = builder.Build();
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);
    auto node = cg->FindNode("RmsNorm_0");
    ASSERT_NE(node, nullptr);
    node->GetOpDesc()->MutableOutputDesc(1)->SetDataType(DT_FLOAT);
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
    ASSERT_TRUE(kernel.IsSupport());
    if (dim == "1") {
      EXPECT_FALSE(kernel.IsReduction());
      EXPECT_EQ(kernel.Readable().find("ops.Mean"), string::npos);
    } else {
      EXPECT_TRUE(kernel.IsReduction());
      EXPECT_NE(kernel.Readable().find("dim=1"), string::npos);
    }
    EXPECT_NE(kernel.Realize<loop::AscOverrides>("rmsnorm_singleton"), nullptr);
  }
}

TEST_F(LoopNodeLoweringUT, LayerNormSingletonReductionAxes) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  for (const auto &dim : {std::string("1"), std::string("4")}) {
    for (const bool v3 : {false, true}) {
      es::Graph builder("layernorm singleton");
      auto x = builder.CreateInput(0, "x", nullptr);
      auto gamma = builder.CreateInput(1, "gamma", nullptr);
      auto beta = builder.CreateInput(2, "beta", nullptr);
      x.SetSymbolShape({"2", dim.c_str(), "1"});
      gamma.SetSymbolShape({dim.c_str(), "1"});
      beta.SetSymbolShape({dim.c_str(), "1"});
      if (v3) {
        auto norm = es::LayerNormV3(x, gamma, beta, -2, -2, 0.001F);
        norm.y.SetSymbolShape({"2", dim.c_str(), "1"});
        norm.mean.SetSymbolShape({"2", "1", "1"});
        norm.rstd.SetSymbolShape({"2", "1", "1"});
        builder.SetOutput(norm.y, 0);
      } else {
        auto norm = es::LayerNorm(x, gamma, beta, -2, -2, 0.001F);
        norm.y.SetSymbolShape({"2", dim.c_str(), "1"});
        norm.mean.SetSymbolShape({"2", "1", "1"});
        norm.variance.SetSymbolShape({"2", "1", "1"});
        builder.SetOutput(norm.y, 0);
      }
      auto graph = builder.Build();
      auto cg = GraphUtilsEx::GetComputeGraph(*graph);
      auto node = cg->FindNode(v3 ? "LayerNormV3_0" : "LayerNorm_0");
      ASSERT_NE(node, nullptr);
      ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
      auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
      ASSERT_TRUE(kernel.IsSupport());
      if (dim == "1") {
        EXPECT_FALSE(kernel.IsReduction());
        EXPECT_EQ(kernel.Readable().find("ops.LayerNormSum"), string::npos);
      } else {
        EXPECT_TRUE(kernel.IsReduction());
        EXPECT_NE(kernel.Readable().find("dim=1"), string::npos);
      }
      EXPECT_NE(kernel.Realize<loop::AscOverrides>("layernorm_singleton"), nullptr);
    }
  }
}

TEST_F(LoopNodeLoweringUT, AddLayerNormSingletonReductionAxes) {
  const auto origin = autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_reduce;
  GE_MAKE_GUARD(
      config, [origin]() { autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = origin; });
  autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_reduce = true;
  for (const auto &dim : {std::string("1"), std::string("4")}) {
    es::Graph builder("addlayernorm singleton");
    auto x1 = builder.CreateInput(0, "x1", nullptr);
    auto x2 = builder.CreateInput(1, "x2", nullptr);
    auto gamma = builder.CreateInput(2, "gamma", nullptr);
    auto beta = builder.CreateInput(3, "beta", nullptr);
    x1.SetSymbolShape({"2", dim.c_str(), "1"});
    x2.SetSymbolShape({"2", dim.c_str(), "1"});
    gamma.SetSymbolShape({dim.c_str(), "1"});
    beta.SetSymbolShape({dim.c_str(), "1"});
    auto norm = es::AddLayerNorm(x1, x2, gamma, beta, nullptr, 0.001F, false);
    norm.y.SetSymbolShape({"2", dim.c_str(), "1"});
    norm.mean.SetSymbolShape({"2", "1", "1"});
    norm.rstd.SetSymbolShape({"2", "1", "1"});
    norm.x.SetSymbolShape({"2", dim.c_str(), "1"});
    builder.SetOutput(norm.y, 0);
    auto graph = builder.Build();
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);
    auto node = cg->FindNode("AddLayerNorm_0");
    ASSERT_NE(node, nullptr);
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    auto kernel = loop::GetKernelBox(node->GetOutDataAnchor(0));
    ASSERT_TRUE(kernel.IsSupport());
    if (dim == "1") {
      EXPECT_FALSE(kernel.IsReduction());
      EXPECT_EQ(kernel.Readable().find("ops.Mean"), string::npos);
    } else {
      EXPECT_TRUE(kernel.IsReduction());
      EXPECT_NE(kernel.Readable().find("dim=1"), string::npos);
    }
    EXPECT_NE(kernel.Realize<loop::AscOverrides>("addlayernorm_singleton"), nullptr);
  }
}

TEST_F(LoopNodeLoweringUT, TransposeLoweringDisabledBySwitchIsSilentOnForceDisablePlatform) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"16", "32", "64"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{1, 0, 2});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"32", "16", "64"});
    es_graph_->SetOutput(transpose, 0);
  }();
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);
  auto &lowering_config = ge::autofuse::AutoFuseConfig::MutableLoweringConfig();
  lowering_config.experimental_lowering_transpose = false;

  ScopedLogRecorder log;
  graphStatus ret_on_other_platform = GRAPH_SUCCESS;
  {
    const ScopedAutofusePlatformGuard platform("3510");
    ASSERT_EQ(platform.Status(), ge::SUCCESS);
    ret_on_other_platform = LoweringManager::Lowering(transpose);
  }
  EXPECT_NE(ret_on_other_platform, GRAPH_SUCCESS);
  EXPECT_EQ(log.Recorder()->CountContains("experimental_lowering_transpose"), 1U);

  log.Recorder()->Clear();
  graphStatus ret_on_2201 = GRAPH_SUCCESS;
  {
    const ScopedAutofusePlatformGuard platform("2201");
    ASSERT_EQ(platform.Status(), ge::SUCCESS);
    ret_on_2201 = LoweringManager::Lowering(transpose);
  }
  EXPECT_EQ(ret_on_2201, ret_on_other_platform);
  EXPECT_EQ(log.Recorder()->CountContains("experimental_lowering_transpose"), 0U);
}

TEST_F(LoopNodeLoweringUT, TransposeLoweringEnabledIsNotBlockedOnForceDisablePlatform) {
  [this]() {
    auto x = es_graph_->CreateInput(0, "x", nullptr);
    x.SetSymbolShape({"16", "32", "64"});
    auto perms = CreateConst(*es_graph_, ge::DT_INT32, {3}, std::vector<int32_t>{1, 0, 2});
    auto transpose = es::Transpose(x, perms);
    transpose.SetSymbolShape({"32", "16", "64"});
    es_graph_->SetOutput(transpose, 0);
  }();
  auto &lowering_config = ge::autofuse::AutoFuseConfig::MutableLoweringConfig();
  lowering_config.experimental_lowering_transpose = true;
  auto graph = es_graph_->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto transpose = cg->FindNode("Transpose_1");
  ASSERT_NE(transpose, nullptr);

  const ScopedAutofusePlatformGuard platform("2201");
  ASSERT_EQ(platform.Status(), ge::SUCCESS);
  ASSERT_EQ(LoweringManager::Lowering(transpose), GRAPH_SUCCESS);
  auto kernel = ge::loop::GetKernelBox(transpose->GetOutDataAnchor(0));
  EXPECT_FALSE(kernel.IsExternKernel());
  lowering_config.experimental_lowering_transpose = false;
}

namespace {
ComputeGraphPtr BuildGatherAndSplitVGraph() {
  es::Graph es_graph("graph");
  auto gather_data = es_graph.CreateInput(0, "data0", nullptr);
  gather_data.SetSymbolShape({"s0", "s1", "s2"});
  auto indices = es_graph.CreateInput(1, "data1", nullptr);
  indices.SetSymbolShape({"s3", "s4"});
  auto gather = es::Gather(gather_data, indices);
  gather.SetSymbolShape({"s3", "s4", "s1", "s2"});
  es_graph.SetOutput(gather, 0);

  auto split_data = es_graph.CreateInput(2, "data2", nullptr);
  split_data.SetSymbolShape({"64", "96", "16"});
  auto size_splits = CreateConst(es_graph, ge::DT_INT64, {3}, std::vector<int64_t>{32, 32, 32});
  auto split_dim = CreateConst(es_graph, ge::DT_INT64, {1}, std::vector<int64_t>{1});
  auto split_outputs = es::SplitV(split_data, size_splits, split_dim, 3);
  int output_index = 1;
  for (auto output : split_outputs) {
    output.SetSymbolShape({"64", "32", "16"});
    es_graph.SetOutput(output.GetEsbTensor(), output_index++);
  }
  auto graph = es_graph.Build();
  return GraphUtilsEx::GetComputeGraph(*graph);
}

void SetGatherIndicesToInt64(const ComputeGraphPtr &cg) {
  const auto indices = cg->FindNode("data1");
  ASSERT_NE(indices, nullptr);
  auto indices_desc = indices->GetOpDesc()->MutableOutputDesc(0);
  indices_desc->SetDataType(DT_INT64);
  indices_desc->SetOriginDataType(DT_INT64);
}
}  // namespace

TEST_F(LoopNodeLoweringUT, DisabledSplitAndGatherLoweringLogsHintWhenNotForceDisabled) {
  auto &lowering_config = ge::autofuse::AutoFuseConfig::MutableLoweringConfig();
  lowering_config.experimental_lowering_split = false;
  lowering_config.experimental_lowering_gather = false;
  const ScopedAutofusePlatformGuard platform("3510");
  ASSERT_EQ(platform.Status(), ge::SUCCESS);

  const auto cg = BuildGatherAndSplitVGraph();
  SetGatherIndicesToInt64(cg);
  ScopedLogRecorder log;
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  const auto gather = cg->FindFirstNodeMatchType("Gather");
  ASSERT_NE(gather, nullptr);
  EXPECT_TRUE(loop::GetKernelBox(gather->GetOutDataAnchor(0)).IsExternKernel());
  const auto split = cg->FindFirstNodeMatchType("SplitV");
  ASSERT_NE(split, nullptr);
  EXPECT_TRUE(loop::GetKernelBox(split->GetOutDataAnchor(0)).IsExternKernel());
  EXPECT_EQ(log.Recorder()->CountContains("--autofuse_enable_pass=split"), 3U);
  EXPECT_EQ(log.Recorder()->CountContains("--autofuse_enable_pass=gather"), 1U);
}

TEST_F(LoopNodeLoweringUT, DisabledGatherLoweringIsSilentOnForceDisablePlatform) {
  auto &lowering_config = ge::autofuse::AutoFuseConfig::MutableLoweringConfig();
  lowering_config.experimental_lowering_gather = false;
  const ScopedAutofusePlatformGuard platform("2201");
  ASSERT_EQ(platform.Status(), ge::SUCCESS);

  const auto cg = BuildGatherAndSplitVGraph();
  SetGatherIndicesToInt64(cg);
  ScopedLogRecorder log;
  ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
  const auto gather = cg->FindFirstNodeMatchType("Gather");
  ASSERT_NE(gather, nullptr);
  EXPECT_TRUE(loop::GetKernelBox(gather->GetOutDataAnchor(0)).IsExternKernel());
  EXPECT_EQ(log.Recorder()->CountContains("--autofuse_enable_pass=gather"), 0U);
  EXPECT_EQ(log.Recorder()->CountContains("--autofuse_enable_pass=split"), 0U);
}

TEST_F(LoopNodeLoweringUT, GuardGen_MatMulFallbackToCubeDoesNotLeakVectorGuard) {
  const bool origin = ge::autofuse::AutoFuseConfig::LoweringConfig().experimental_lowering_matmul;
  GE_MAKE_GUARD(config, [origin]() {
    ge::autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_matmul = origin;
  });
  ge::autofuse::AutoFuseConfig::MutableLoweringConfig().experimental_lowering_matmul = true;

  auto verify = [](const char *name, bool is_bmm, const std::vector<const char *> &sx,
                   const std::vector<const char *> &sy, const std::vector<const char *> &so,
                   const std::vector<std::tuple<int64_t, size_t, size_t>> &syms) {
    es::Graph builder(name);
    auto x = builder.CreateInput(0, "x", nullptr);
    auto y = builder.CreateInput(1, "y", nullptr);
    x.SetSymbolShape(sx);
    y.SetSymbolShape(sy);
    auto out = is_bmm ? es::BatchMatMulV2(x, y, nullptr, nullptr) : es::MatMulV2(x, y, nullptr, nullptr);
    out.SetSymbolShape(so);
    builder.SetOutput(out, 0);
    auto graph = builder.Build();
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);
    auto node = cg->FindFirstNodeMatchType(is_bmm ? "BatchMatMulV2" : "MatMulV2");
    ASSERT_NE(node, nullptr);

    auto shape_env = ShapeEnvAttr(ShapeEnvSetting(false, DynamicMode::kDynamic));
    SetCurShapeEnvContext(&shape_env);
    GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
    for (const auto &s : syms) {
      (void)shape_env.CreateSymbol(std::get<0>(s),
                                   std::make_shared<GraphInputShapeSourceStub>(std::get<1>(s), std::get<2>(s)));
    }
    ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
    EXPECT_TRUE(loop::GetKernelBox(node->GetOutDataAnchor(0)).IsCube());
    EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
  };

  verify("matmul_dynamic_k_n_hint_1", false, {"s0", "s1"}, {"s1", "s2"}, {"s0", "s2"},
         {{4, 0, 0}, {16, 0, 1}, {1, 1, 1}});
  verify("bmm_large_k_n_hint_8", true, {"s0", "s1", "64"}, {"s0", "64", "s2"}, {"s0", "s1", "s2"},
         {{2, 0, 0}, {4, 0, 1}, {8, 1, 2}});
}

TEST_F(LoopNodeLoweringUT, GuardGen_ComplementaryBroadcastCheckNoSpuriousOrLeakedGuards) {
  ScopedAutofusePlatform platform("2201");
  ASSERT_EQ(platform.Status(), GRAPH_SUCCESS);
  {
    es::Graph builder("logical_and_identical_shapes");
    auto x = builder.CreateInput(0, "x", nullptr);
    auto y = builder.CreateInput(1, "y", nullptr);
    x.SetSymbolShape({"s0", "s1"});
    y.SetSymbolShape({"s0", "s1"});
    auto logical = es::LogicalAnd(x, y);
    logical.SetSymbolShape({"s0", "s1"});
    builder.SetOutput(logical, 0);
    auto graph = builder.Build();
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);
    auto node = cg->FindFirstNodeMatchType("LogicalAnd");
    ASSERT_NE(node, nullptr);
    for (const auto &in : node->GetInDataNodes()) {
      in->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_BOOL);
    }
    node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_BOOL);

    auto shape_env = ShapeEnvAttr(ShapeEnvSetting(false, DynamicMode::kDynamic));
    SetCurShapeEnvContext(&shape_env);
    GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
    (void)shape_env.CreateSymbol(4, std::make_shared<GraphInputShapeSourceStub>(0, 0));
    (void)shape_env.CreateSymbol(8, std::make_shared<GraphInputShapeSourceStub>(0, 1));

    ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
    EXPECT_FALSE(loop::GetKernelBox(node->GetOutDataAnchor(0)).IsExternKernel());
    EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
  }
  {
    es::Graph builder("logical_and_complementary_rejected");
    auto x = builder.CreateInput(0, "x", nullptr);
    auto y = builder.CreateInput(1, "y", nullptr);
    x.SetSymbolShape({"s0", "1"});
    y.SetSymbolShape({"1", "s1"});
    auto logical = es::LogicalAnd(x, y);
    logical.SetSymbolShape({"s0", "s1"});
    builder.SetOutput(logical, 0);
    auto graph = builder.Build();
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);
    auto node = cg->FindFirstNodeMatchType("LogicalAnd");
    ASSERT_NE(node, nullptr);
    for (const auto &in : node->GetInDataNodes()) {
      in->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_BOOL);
    }
    node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_BOOL);

    auto shape_env = ShapeEnvAttr(ShapeEnvSetting(false, DynamicMode::kDynamic));
    SetCurShapeEnvContext(&shape_env);
    GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
    (void)shape_env.CreateSymbol(1, std::make_shared<GraphInputShapeSourceStub>(0, 0));
    (void)shape_env.CreateSymbol(8, std::make_shared<GraphInputShapeSourceStub>(1, 1));

    ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
    EXPECT_TRUE(loop::GetKernelBox(node->GetOutDataAnchor(0)).IsExternKernel());
    EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
  }
  {
    es::Graph builder("logical_and_dynamic_complementary_rejected");
    auto x = builder.CreateInput(0, "x", nullptr);
    auto y = builder.CreateInput(1, "y", nullptr);
    x.SetSymbolShape({"1", "s1"});
    y.SetSymbolShape({"s0", "s2"});
    auto logical = es::LogicalAnd(x, y);
    logical.SetSymbolShape({"s0", "s1"});
    builder.SetOutput(logical, 0);
    auto graph = builder.Build();
    auto cg = GraphUtilsEx::GetComputeGraph(*graph);
    auto node = cg->FindFirstNodeMatchType("LogicalAnd");
    ASSERT_NE(node, nullptr);
    for (const auto &in : node->GetInDataNodes()) {
      in->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_BOOL);
    }
    node->GetOpDesc()->MutableOutputDesc(0)->SetDataType(DT_BOOL);

    auto shape_env = ShapeEnvAttr(ShapeEnvSetting(false, DynamicMode::kDynamic));
    SetCurShapeEnvContext(&shape_env);
    GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
    (void)shape_env.CreateSymbol(4, std::make_shared<GraphInputShapeSourceStub>(1, 0));
    (void)shape_env.CreateSymbol(8, std::make_shared<GraphInputShapeSourceStub>(0, 1));
    (void)shape_env.CreateSymbol(1, std::make_shared<GraphInputShapeSourceStub>(1, 1));

    ASSERT_EQ(LoweringManager::LoweringGraph(cg), GRAPH_SUCCESS);
    EXPECT_TRUE(loop::GetKernelBox(node->GetOutDataAnchor(0)).IsExternKernel());
    EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
  }
}

TEST_F(LoopNodeLoweringUT, GuardGen_StridedSliceLoweringBeginMaskAndNegativeBegin) {
  es::Graph builder("strided_slice_d_begin_mask");
  auto x = builder.CreateInput(0, "x", nullptr);
  x.SetSymbolShape({"s0", "s1"});
  auto slice = es::StridedSliceD(x, {-1, 100}, {8, 16}, {1, 1}, 2, 0, 0, 0, 0);
  slice.SetSymbolShape({"1", "s1"});
  builder.SetOutput(slice, 0);
  auto graph = builder.Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  auto node = cg->FindFirstNodeMatchType("StridedSliceD");
  ASSERT_NE(node, nullptr);

  auto shape_env = ShapeEnvAttr(ShapeEnvSetting(false, DynamicMode::kDynamic));
  SetCurShapeEnvContext(&shape_env);
  GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
  (void)shape_env.CreateSymbol(8, std::make_shared<GraphInputShapeSourceStub>(0, 0));
  (void)shape_env.CreateSymbol(16, std::make_shared<GraphInputShapeSourceStub>(0, 1));

  ASSERT_EQ(LoweringManager::Lowering(node), GRAPH_SUCCESS);
  const size_t guard_count = shape_env.GetAllSymbolCheckInfos().size();
  ASSERT_EQ(guard_count, 1U);
  EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Not(sym::Lt(Symbol("s0") - Symbol(1), Symbol(0)))));

  StrdedSliceIndexInputs clamped{{Symbol(-16)}, {Symbol(1)}, {}};
  ASSERT_EQ(InferShapeStridedSlice({Symbol(8)}, StridedSliceMaskAttr{}, clamped), GRAPH_SUCCESS);
  ASSERT_EQ(clamped.start_indexes.size(), 1U);
  EXPECT_EQ(clamped.start_indexes[0], Symbol(0));
  EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), guard_count);
}

TEST_F(LoopNodeLoweringUT, GuardGen_StridedSliceClampEqualityBoundaryDoesNotMiss) {
  {
    ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
    SetCurShapeEnvContext(&shape_env);
    GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
    const Expression s0 = shape_env.CreateSymbol(4, std::make_shared<GraphInputShapeSourceStub>(0, 0));

    StrdedSliceIndexInputs upper_clamped{{Symbol(8)}, {Symbol(1)}, {}};
    ASSERT_EQ(InferShapeStridedSlice({s0}, StridedSliceMaskAttr{}, upper_clamped), GRAPH_SUCCESS);
    ASSERT_EQ(upper_clamped.start_indexes.size(), 1U);
    EXPECT_EQ(upper_clamped.start_indexes[0], s0);
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(s0, Symbol(8))));
    EXPECT_FALSE(shape_env.HasSymbolCheckInfo(sym::Lt(s0, Symbol(8))));
    for (const auto &info : shape_env.GetAllSymbolCheckInfos()) {
      const Expression at_eq = info.expr.Replace({{s0, Symbol(8)}}).Simplify();
      bool holds = false;
      ASSERT_TRUE(at_eq.GetConstValue(holds)) << info.expr.Str().get();
      EXPECT_TRUE(holds) << info.expr.Str().get();
    }
  }
  {
    ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
    SetCurShapeEnvContext(&shape_env);
    GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
    const Expression s0 = shape_env.CreateSymbol(4, std::make_shared<GraphInputShapeSourceStub>(0, 0));
    ASSERT_TRUE(EXPECT_SYMBOL_LE(s0, Symbol(8)));
    const size_t before_count = shape_env.GetAllSymbolCheckInfos().size();

    StrdedSliceIndexInputs upper_clamped{{Symbol(8)}, {Symbol(1)}, {}};
    ASSERT_EQ(InferShapeStridedSlice({s0}, StridedSliceMaskAttr{}, upper_clamped), GRAPH_SUCCESS);
    EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), before_count);
  }
  {
    ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
    SetCurShapeEnvContext(&shape_env);
    GE_MAKE_GUARD(reset_env, []() { SetCurShapeEnvContext(nullptr); });
    const Expression s0 = shape_env.CreateSymbol(4, std::make_shared<GraphInputShapeSourceStub>(0, 0));

    StrdedSliceIndexInputs lower_clamped{{Symbol(-8)}, {Symbol(1)}, {}};
    ASSERT_EQ(InferShapeStridedSlice({s0}, StridedSliceMaskAttr{}, lower_clamped), GRAPH_SUCCESS);
    ASSERT_EQ(lower_clamped.start_indexes.size(), 1U);
    EXPECT_EQ(lower_clamped.start_indexes[0], Symbol(0));
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(s0 - Symbol(8), Symbol(0))));
    EXPECT_FALSE(shape_env.HasSymbolCheckInfo(sym::Lt(s0 - Symbol(8), Symbol(0))));
    for (const auto &info : shape_env.GetAllSymbolCheckInfos()) {
      const Expression at_eq = info.expr.Replace({{s0, Symbol(8)}}).Simplify();
      bool holds = false;
      ASSERT_TRUE(at_eq.GetConstValue(holds)) << info.expr.Str().get();
      EXPECT_TRUE(holds) << info.expr.Str().get();
    }
  }
}

}  // namespace ge
