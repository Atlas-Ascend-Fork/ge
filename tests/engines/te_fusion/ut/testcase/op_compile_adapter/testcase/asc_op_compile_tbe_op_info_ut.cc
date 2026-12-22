/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "tensor_engine/tbe_attr_value.h"
#include "tensor_engine/tbe_op_info.h"
#include "tensor_engine/tbe_op_param.h"
#include "tensor_engine/tbe_op_tensor.h"

namespace te {
namespace {

TEST(AscTbeOpInfoUT, attr_value_equal_scalar_types) {
  TbeAttrValue a1("a", int8_t(1));
  TbeAttrValue a2("a", int8_t(1));
  EXPECT_TRUE(a1 == a2);

  TbeAttrValue b1("b", int32_t(3));
  TbeAttrValue b2("b", int32_t(4));
  EXPECT_FALSE(b1 == b2);

  TbeAttrValue c1("c", std::string("relu"));
  TbeAttrValue c2("c", std::string("relu"));
  EXPECT_TRUE(c1 == c2);

  TbeAttrValue d1("d", true);
  TbeAttrValue d2("d", false);
  EXPECT_FALSE(d1 == d2);

  TbeAttrValue e1("e", 1.5f);
  TbeAttrValue e2("e", 1.5f);
  EXPECT_TRUE(e1 == e2);
}

TEST(AscTbeOpInfoUT, attr_value_equal_list_float_double) {
  TbeAttrValue a1("lf", std::vector<float>{1.0f, 2.0f});
  TbeAttrValue a2("lf", std::vector<float>{1.0f, 2.0f});
  EXPECT_TRUE(a1 == a2);

  TbeAttrValue a3("lf", std::vector<float>{1.0f, 3.0f});
  EXPECT_FALSE(a1 == a3);

  TbeAttrValue a4("lf", std::vector<float>{1.0f});
  EXPECT_FALSE(a1 == a4);

  TbeAttrValue b1("ld", std::vector<double>{1.0, 2.0});
  TbeAttrValue b2("ld", std::vector<double>{1.0, 2.0});
  EXPECT_TRUE(b1 == b2);

  TbeAttrValue b3("ld", std::vector<double>{1.0, 3.0});
  EXPECT_FALSE(b1 == b3);

  TbeAttrValue b4("ld", std::vector<double>{1.0});
  EXPECT_FALSE(b1 == b4);
}

TEST(AscTbeOpInfoUT, attr_value_equal_other_lists) {
  TbeAttrValue a1("li", std::vector<int64_t>{1, 2});
  TbeAttrValue a2("li", std::vector<int64_t>{1, 2});
  EXPECT_TRUE(a1 == a2);
  TbeAttrValue a3("li", std::vector<int64_t>{1, 3});
  EXPECT_FALSE(a1 == a3);

  TbeAttrValue b1("ls", std::vector<std::string>{"a", "b"});
  TbeAttrValue b2("ls", std::vector<std::string>{"a", "b"});
  EXPECT_TRUE(b1 == b2);
  TbeAttrValue b3("ls", std::vector<std::string>{"a", "c"});
  EXPECT_FALSE(b1 == b3);

  TbeAttrValue c1("lli", std::vector<std::vector<int64_t>>{{1, 2}});
  TbeAttrValue c2("lli", std::vector<std::vector<int64_t>>{{1, 2}});
  EXPECT_TRUE(c1 == c2);
  TbeAttrValue c3("lli", std::vector<std::vector<int64_t>>{{1, 3}});
  EXPECT_FALSE(c1 == c3);
}

TEST(AscTbeOpInfoUT, op_tensor_equal) {
  TbeOpTensor t1("x", {1, 2}, "float", "NCHW");
  TbeOpTensor t2("x", {1, 2}, "float", "NCHW");
  EXPECT_TRUE(t1 == t2);

  TbeOpTensor t3("x", {1, 3}, "float", "NCHW");
  EXPECT_FALSE(t1 == t3);

  TbeOpTensor t4("x", {1, 2}, "float16", "NCHW");
  EXPECT_FALSE(t1 == t4);
}

TEST(AscTbeOpInfoUT, op_param_equal) {
  TbeOpTensor t1("x", {1, 2}, "float", "NCHW");
  TbeOpTensor t2("x", {1, 3}, "float", "NCHW");
  TbeOpParam p1(TT_REQ, {t1});
  TbeOpParam p2(TT_REQ, {t1});
  EXPECT_TRUE(p1 == p2);

  TbeOpParam p3(TT_REQ, {t1, t2});
  EXPECT_FALSE(p1 == p3);

  TbeOpParam p4(TT_OPT, {t1});
  EXPECT_FALSE(p1 == p4);

  TbeOpParam p5;
  p5.SetTensor(t2);
  EXPECT_FALSE(p1 == p5);
}

TEST(AscTbeOpInfoUT, op_info_equal) {
  TbeOpInfo a("add", "module", "Add", "AiCore");
  TbeOpInfo b("add", "module", "Add", "AiCore");
  EXPECT_TRUE(a == b);

  TbeOpInfo c("mul", "module", "Add", "AiCore");
  EXPECT_FALSE(a == c);

  TbeOpTensor t1("x", {1, 2}, "float", "NCHW");
  TbeOpTensor t2("x", {1, 2}, "float", "NCHW");
  TbeOpParam p1(TT_REQ, {t1});
  TbeOpParam p2(TT_REQ, {t2});
  a.AddInput(p1);
  b.AddInput(p2);
  EXPECT_TRUE(a == b);

  TbeOpTensor t3("x", {1, 3}, "float", "NCHW");
  TbeOpParam p3(TT_REQ, {t3});
  TbeOpInfo d("add", "module", "Add", "AiCore");
  d.AddInput(p3);
  EXPECT_FALSE(a == d);

  TbeOpInfo e("add", "module", "Add", "AiCore");
  EXPECT_FALSE(a == e);

  TbeOpInfo f("add", "module", "Add", "AiCore");
  f.AddOutput(p2);
  EXPECT_FALSE(a == f);

  TbeAttrValue attr("k", int32_t(1));
  TbeOpInfo g("add", "module", "Add", "AiCore");
  g.AddAttrValue(attr);
  EXPECT_FALSE(a == g);
}

TEST(AscTbeOpInfoUT, normalize_func_name) {
  TbeOpInfo op("n", "m", "Add", "AiCore");
  std::string f1 = "AbcDef";
  op.NormalizeFuncName(f1);
  EXPECT_EQ(f1, "abc_def");

  std::string f2 = "Abc2Def";
  op.NormalizeFuncName(f2);
  EXPECT_EQ(f2, "abc2_def");

  std::string f3 = "Abc2DEf";
  op.NormalizeFuncName(f3);
  EXPECT_EQ(f3, "abc2d_ef");
}

TEST(AscTbeOpInfoUT, get_module_name) {
  TbeOpInfo op1("n", "", "Add", "AiCore");
  std::string m1;
  EXPECT_TRUE(op1.GetModuleName(m1));
  EXPECT_EQ(m1, "topi/cce/add");

  TbeOpInfo op2("n", ".", "Add", "AiCore");
  std::string m2;
  EXPECT_TRUE(op2.GetModuleName(m2));
  EXPECT_EQ(m2, "add");

  TbeOpInfo op3("n", "custom/path", "Add", "AiCore");
  std::string m3;
  EXPECT_TRUE(op3.GetModuleName(m3));
  EXPECT_EQ(m3, "custom/path/add");

  TbeOpInfo op4("n", "custom", "Add", "AiCore");
  op4.SetOpFileName("kernel.py");
  std::string m4;
  EXPECT_TRUE(op4.GetModuleName(m4));
  EXPECT_EQ(m4, "custom/kernel.py");
}

TEST(AscTbeOpInfoUT, get_func_name) {
  TbeOpInfo op1("n", "m", "Add", "AiCore");
  std::string f1;
  op1.GetFuncName(f1);
  EXPECT_FALSE(f1.empty());

  TbeOpInfo op2("n", "m", "Add", "AiCore");
  op2.SetOpFuncName("custom_func");
  std::string f2;
  op2.GetFuncName(f2);
  EXPECT_EQ(f2, "custom_func");
}

}  // namespace
}  // namespace te
