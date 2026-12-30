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
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"
#include <utility>
#include <common/plugin/ge_make_unique_util.h>
#include <symengine/symengine_rcp.h>
#include "graph/utils/graph_utils_ex.h"
#include "exe_graph/lowering/kernel_run_context_builder.h"
#include "faker/space_registry_faker.h"
#include "exe_graph/runtime/infer_symbol_context.h"
#include "exe_graph/runtime/symbolic_types.h"
#include "register/op_impl_registry.h"
#include "attribute_group/attr_group_shape_env.h"
#include "graph/optimize/symbolic/shape_env_guarder.h"
#include "graph/optimize/symbolic/symbolic_kernel_factory.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_symbolizer.h"
#include <common_error_codes.h>
#include "graph_metadef/graph/debug/ge_util.h"

namespace ge {
namespace {
template <typename T>
std::vector<void *> GetVoidPtr(const std::vector<std::unique_ptr<T>> &outputs_holders) {
  std::vector<void *> outputs;
  outputs.reserve(outputs_holders.size());
  for (const auto &output_holder : outputs_holders) {
    outputs.push_back(output_holder.get());
  }
  return outputs;
}

gert::OpImplKernelRegistry::InferSymbolKernelFunc GetInferFunc(const std::string &op_type) {
  return gert::OpImplInferSymbolShapeRegistry::GetInstance().GetOpImpl(op_type.c_str());
}

class InferSymbolShapeContextTestBuilder {
 public:
  InferSymbolShapeContextTestBuilder() = default;

  InferSymbolShapeContextTestBuilder(std::string op_type, std::string op_name)
      : op_name_(std::move(op_name)), op_type_(std::move(op_type)) {}

  ~InferSymbolShapeContextTestBuilder() {
    Destroy();
  }

  // shape是指输入的symbol shape，symbol_value是指输入的symbolic value
  // 只有data dependent时传symbol_value才有意义
  InferSymbolShapeContextTestBuilder &AppendInputSymbolTensor(
      const gert::SymbolShape &shape, bool is_data_dependent = false,
      const std::vector<ge::Expression> *symbol_value = nullptr) {
    auto input_holder = ge::ComGraphMakeUnique<gert::SymbolTensor>();
    if (input_holder == nullptr) {
      GELOGE(GRAPH_FAILED, "Failed to malloc input holder.");
      return *this;
    }
    gert::SymbolShape input_origin_symbol_shape;
    for (size_t i = 0U; i < shape.GetDimNum(); ++i) {
      input_origin_symbol_shape.AppendDim(shape.GetDim(i));
    }
    input_holder->SetOriginSymbolShape(input_origin_symbol_shape);
    if (is_data_dependent) {
      if (symbol_value == nullptr) {
        GELOGE(GRAPH_FAILED, "symbol_value is nullptr while is_data_dependent is true!.");
      } else {
        auto symbolic_value_unique = ge::MakeUnique<std::vector<ge::Expression>>(*symbol_value);
        if (symbolic_value_unique != nullptr) {
          SymbolicInferUtil::SetSymbolicValues(*input_holder, *symbolic_value_unique);
        }
      }
    }
    input_holders_.emplace_back(std::move(input_holder));
    return *this;
  }

  InferSymbolShapeContextTestBuilder &AppendInputSymbolTensor(const gert::SymbolTensor &tensor) {
    if (tensor.HasValue()) {
      auto symbol_value = SymbolicInferUtil::GetSymbolicValues(tensor);
      return this->AppendInputSymbolTensor(tensor.GetOriginSymbolShape(), true, &symbol_value);
    }
    return this->AppendInputSymbolTensor(tensor.GetOriginSymbolShape(), true, nullptr);
  }

  InferSymbolShapeContextTestBuilder &OutputNum(size_t num) {
    output_holders_.reserve(num);
    for (size_t i = 0U; i < num; ++i) {
      auto output_holder = ge::ComGraphMakeUnique<gert::SymbolShape>();
      output_holders_.emplace_back(std::move(output_holder));
    }
    return *this;
  }

  OpDescPtr GetOrCreateOpDescPtr() {
    if (op_desc_ == nullptr) {
      op_desc_ = ComGraphMakeShared<OpDesc>(op_name_, op_type_);
    }
    return op_desc_;
  }

  gert::InferSymbolContext *Build() {
    if (op_desc_ == nullptr) {
      op_desc_ = ComGraphMakeShared<OpDesc>(op_name_, op_type_);
    }
    kernel_context_holder_ = gert::KernelRunContextBuilder()
                                 .Inputs(GetVoidPtr<gert::SymbolTensor>(input_holders_))
                                 .Outputs(GetVoidPtr<gert::SymbolShape>(output_holders_))
                                 .Build(op_desc_);
    auto infer_context = reinterpret_cast<gert::InferSymbolContext *>(kernel_context_holder_.context_);
    return infer_context;
  }

  void Destroy() {
    input_holders_.clear();
    output_holders_.clear();
    op_desc_ = nullptr;
    kernel_context_holder_.value_holder_.clear();
    kernel_context_holder_.context_holder_.reset();
    kernel_context_holder_.compute_node_extend_holder_.reset();
    kernel_context_holder_.buffer_pool_ = gert::bg::BufferPool();
    kernel_context_holder_.context_ = nullptr;
  }

 private:
  std::string op_name_;
  std::string op_type_;
  OpDescPtr op_desc_;
  std::vector<std::unique_ptr<gert::SymbolTensor>> input_holders_;
  std::vector<std::unique_ptr<gert::SymbolShape>> output_holders_;
  gert::KernelContextHolder kernel_context_holder_;
};

#define EXPECT_RUN_CONCATV2D_TEST(input_shapes, attr_value, output_shapes, exp_status)                   \
  {                                                                                                      \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                                        \
    auto op_descPtr = builder.GetOrCreateOpDescPtr();                                                    \
    op_descPtr->AppendIrAttrName(attr_name);                                                             \
    AttrUtils::SetInt(op_descPtr, attr_name, attr_value);                                                \
    op_descPtr->AppendIrAttrName("N");                                                                   \
    AttrUtils::SetInt(op_descPtr, "N", static_cast<int64_t>(input_shapes.size()));                       \
    op_descPtr->AddDynamicInputDesc("x", input_shapes.size(), true);                                     \
    for (auto &shape : input_shapes) {                                                                   \
      builder.AppendInputSymbolTensor(shape);                                                            \
    }                                                                                                    \
                                                                                                         \
    auto infer_context = builder.OutputNum(output_shapes.size()).Build();                                \
    auto func = GetInferFunc(infer_context->GetNodeType());                                              \
    ASSERT_TRUE(func != nullptr);                                                                        \
    ASSERT_EQ(func(infer_context), exp_status);                                                          \
    if (exp_status == ge::GRAPH_SUCCESS) {                                                               \
      for (size_t i = 0; i < output_shapes.size(); i++) {                                                \
        ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDimNum(), output_shapes.at(i).GetDimNum()); \
        for (size_t j = 0; j < infer_context->GetOutputSymbolShape(i)->GetDimNum(); j++) {               \
          ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDim(j), output_shapes.at(i).GetDim(j));   \
        }                                                                                                \
      }                                                                                                  \
    }                                                                                                    \
  }

void ConcatV2DTest(const std::string &op_type) {
  using namespace gert;
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 4));

  auto k1 = Symbol(1);
  auto k3 = Symbol(3);

  auto op_name = "concat";
  auto attr_name = "concat_dim";
  vector<SymbolShape> input_shapes;
  vector<SymbolShape> output_shapes;
  // 场景1：多轴，多输入，只有拼接轴dim不同，拼接轴非首尾 且 正 -> 正常
  input_shapes = {SymbolShape({s0, s2, s1}), SymbolShape({s0, s3, s1}), SymbolShape({s0, s4, s1})};
  output_shapes = {SymbolShape({s0, s2 + s3 + s4, s1})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 1, output_shapes, GRAPH_SUCCESS);

  // 场景2：多轴，多输入，只有拼接轴dim不同，拼接轴为尾 且 负 -> 正常
  input_shapes = {SymbolShape({s0, s1, s2}), SymbolShape({s0, s1, s3}), SymbolShape({s0, s1, s4})};
  output_shapes = {SymbolShape({s0, s1, s2 + s3 + s4})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -1, output_shapes, GRAPH_SUCCESS);

  // 场景3：多轴，多输入，只有拼接轴dim不同，拼接轴为首 且 负 -> 正常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -3, output_shapes, GRAPH_SUCCESS);

  // 场景4：多轴，多输入，只有拼接轴dim不同，拼接轴为正 但 越界 -> 异常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 5, output_shapes, PARAM_INVALID);

  // 场景5：多轴，多输入，只有拼接轴dim不同，拼接轴为负 但 越界 -> 异常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -5, output_shapes, PARAM_INVALID);

  // 场景6：多轴，多输入，只有拼接轴dim不同，拼接轴为负 但 越界 -> 异常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -5, output_shapes, PARAM_INVALID);

  // 场景7：多轴，多输入，多个轴dim不同，拼接轴正常 -> 异常
  input_shapes = {SymbolShape({s2, s1, s2}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 0, output_shapes, GRAPH_PARAM_INVALID);

  // 场景8：多轴，单输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 0, output_shapes, GRAPH_SUCCESS);

  // 场景9：多轴，单输入，拼接轴异常 -> 正常
  input_shapes = {SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -10, output_shapes, GRAPH_SUCCESS);

  // 场景10：单轴，多输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape({s2}), SymbolShape({s3}), SymbolShape({s4})};
  output_shapes = {SymbolShape({s2 + s3 + s4})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 0, output_shapes, GRAPH_SUCCESS);

  // 场景11：单轴，多输入，拼接轴异常 -> 异常
  input_shapes = {SymbolShape({s2}), SymbolShape({s3}), SymbolShape({s4})};
  output_shapes = {SymbolShape({s2 + s3 + s4})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -2, output_shapes, PARAM_INVALID);

  // 场景12：标量，多输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape(), SymbolShape(), SymbolShape()};
  output_shapes = {SymbolShape({k3})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 0, output_shapes, GRAPH_SUCCESS);

  // 场景13：标量，多输入，拼接轴异常 -> 异常
  input_shapes = {SymbolShape(), SymbolShape(), SymbolShape()};
  output_shapes = {SymbolShape({k3})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -3, output_shapes, PARAM_INVALID);

  // 场景14：标量，单输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape()};
  output_shapes = {SymbolShape()};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 0, output_shapes, GRAPH_SUCCESS);

  // 场景15：标量，单输入，拼接轴异常 -> 正常
  input_shapes = {SymbolShape()};
  output_shapes = {SymbolShape()};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -3, output_shapes, GRAPH_SUCCESS);
}

#define RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, exp_status)                            \
  {                                                                                                      \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                                        \
    auto op_descPtr = builder.GetOrCreateOpDescPtr();                                                    \
    op_descPtr->AppendIrAttrName("N");                                                                   \
    AttrUtils::SetInt(op_descPtr, "N", static_cast<int64_t>(input_shapes.size()));                       \
    if (op_type.find("V2") != std::string::npos) {                                                       \
      op_descPtr->AddDynamicInputDesc("x", input_shapes.size(), true);                                   \
      op_descPtr->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));                            \
      for (auto &shape : input_shapes) {                                                                 \
        builder.AppendInputSymbolTensor(shape);                                                          \
      }                                                                                                  \
      builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &dim_value);                            \
    } else {                                                                                             \
      op_descPtr->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));                            \
      op_descPtr->AddDynamicInputDesc("x", input_shapes.size(), true);                                   \
      builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &dim_value);                            \
      for (auto &shape : input_shapes) {                                                                 \
        builder.AppendInputSymbolTensor(shape);                                                          \
      }                                                                                                  \
    }                                                                                                    \
    auto infer_context = builder.OutputNum(output_shapes.size()).Build();                                \
    auto func = GetInferFunc(infer_context->GetNodeType());                                              \
    ASSERT_TRUE(func != nullptr);                                                                        \
    ASSERT_EQ(func(infer_context), exp_status);                                                          \
    if (exp_status == ge::GRAPH_SUCCESS) {                                                               \
      for (size_t i = 0; i < output_shapes.size(); i++) {                                                \
        ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDimNum(), output_shapes.at(i).GetDimNum()); \
        for (size_t j = 0; j < infer_context->GetOutputSymbolShape(i)->GetDimNum(); j++) {               \
          ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDim(j), output_shapes.at(i).GetDim(j));   \
        }                                                                                                \
      }                                                                                                  \
    }                                                                                                    \
  }

void ConcatV2Test(const std::string &op_type) {
  using namespace gert;
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  Symbol s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  Symbol s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  Symbol s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  Symbol s3 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 3));
  Symbol s4 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 4));

  auto k1 = Symbol(1);
  auto k3 = Symbol(3);

  auto op_name = "concat";
  vector<SymbolShape> input_shapes;
  vector<SymbolShape> output_shapes;
  std::vector<ge::Expression> dim_value = {Symbol(1)};
  // 场景1：多轴，多输入，只有拼接轴dim不同，拼接轴非首尾 且 正 -> 正常
  input_shapes = {SymbolShape({s0, s2, s1}), SymbolShape({s0, s3, s1}), SymbolShape({s0, s4, s1})};
  output_shapes = {SymbolShape({s0, s2 + s3 + s4, s1})};
  dim_value = {Symbol(1)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景2：多轴，多输入，只有拼接轴dim不同，拼接轴为尾 且 负 -> 正常
  input_shapes = {SymbolShape({s0, s1, s2}), SymbolShape({s0, s1, s3}), SymbolShape({s0, s1, s4})};
  output_shapes = {SymbolShape({s0, s1, s2 + s3 + s4})};
  dim_value = {Symbol(-1)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景3：多轴，多输入，只有拼接轴dim不同，拼接轴为首 且 负 -> 正常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  dim_value = {Symbol(-3)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景4：多轴，多输入，只有拼接轴dim不同，拼接轴为正 但 越界 -> 异常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  dim_value = {Symbol(5)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, PARAM_INVALID);

  // 场景5：多轴，多输入，只有拼接轴dim不同，拼接轴为负 但 越界 -> 异常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  dim_value = {Symbol(-5)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, PARAM_INVALID);

  // 场景6：多轴，多输入，只有拼接轴dim不同，拼接轴为负 但 越界 -> 异常
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, PARAM_INVALID);

  // 场景7：多轴，多输入，多个轴dim不同，拼接轴正常 -> 异常
  input_shapes = {SymbolShape({s2, s1, s2}), SymbolShape({s3, s1, s0}), SymbolShape({s4, s1, s0})};
  output_shapes = {SymbolShape({s2 + s3 + s4, s1, s0})};
  dim_value = {Symbol(0)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_PARAM_INVALID);

  // 场景8：多轴，单输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, s1, s0})};
  dim_value = {Symbol(0)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景9：多轴，单输入，拼接轴异常 -> 正常
  input_shapes = {SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, s1, s0})};
  dim_value = {Symbol(-10)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景10：单轴，多输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape({s2}), SymbolShape({s3}), SymbolShape({s4})};
  output_shapes = {SymbolShape({s2 + s3 + s4})};
  dim_value = {Symbol(0)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景11：单轴，多输入，拼接轴异常 -> 异常
  input_shapes = {SymbolShape({s2}), SymbolShape({s3}), SymbolShape({s4})};
  output_shapes = {SymbolShape({s2 + s3 + s4})};
  dim_value = {Symbol(-2)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, PARAM_INVALID);

  // 场景12：标量，多输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape(), SymbolShape(), SymbolShape()};
  output_shapes = {SymbolShape({k3})};
  dim_value = {Symbol(0)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景13：标量，多输入，拼接轴异常 -> 异常
  input_shapes = {SymbolShape(), SymbolShape(), SymbolShape()};
  output_shapes = {SymbolShape({k3})};
  dim_value = {Symbol(-3)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, PARAM_INVALID);

  // 场景15：标量，单输入，拼接轴异常 -> 正常
  input_shapes = {SymbolShape()};
  output_shapes = {SymbolShape()};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景14：标量，单输入，拼接轴正常 -> 正常
  input_shapes = {SymbolShape()};
  output_shapes = {SymbolShape()};
  dim_value = {Symbol(0)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, GRAPH_SUCCESS);

  // 场景15：标量，单输入，拼接轴异常 -> 异常
  input_shapes = {SymbolShape()};
  output_shapes = {SymbolShape()};
  dim_value = {Symbol(1.1)};
  RUN_CONCATV2_TEST(input_shapes, dim_value, output_shapes, UNSUPPORTED);

  input_shapes = {SymbolShape()};
  output_shapes = {SymbolShape()};
  {
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);
    auto op_descPtr = builder.GetOrCreateOpDescPtr();
    op_descPtr->AppendIrAttrName("N");
    AttrUtils::SetInt(op_descPtr, "N", static_cast<int64_t>(input_shapes.size()));
    op_descPtr->AddDynamicInputDesc("x", input_shapes.size(), true);
    op_descPtr->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
    for (auto &shape : input_shapes) {
      builder.AppendInputSymbolTensor(shape);
    }
    builder.AppendInputSymbolTensor(gert::SymbolShape(), true, nullptr);
    auto infer_context = builder.OutputNum(output_shapes.size()).Build();
    auto func = GetInferFunc(infer_context->GetNodeType());
    ASSERT_TRUE(func != nullptr);
    ASSERT_EQ(func(infer_context), UNSUPPORTED);
  }
}
}  // namespace

class SymbolicShapeInferFuncUT : public testing::Test {
 public:
 protected:
  static void SetUpTestSuite() {
    gert::SpaceRegistryFaker::CreateDefaultSpaceRegistry();
  }
  static void TearDownTestSuite() {}
  void SetUp() override {
    const auto env_ptr = getenv("LD_PRELOAD");
    if (env_ptr != nullptr) {
      env = env_ptr;
      unsetenv("LD_PRELOAD");
    }
  }
  void TearDown() override {
    if (!env.empty()) {
      setenv("LD_PRELOAD", env.c_str(), 1);
    }
  }
  std::string env;
};
#define RUN_BROADCAST_TEST(input_shape0, input_shape1, expect_output_shape)                                       \
  {                                                                                                               \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                                                 \
    auto infer_context =                                                                                          \
        builder.AppendInputSymbolTensor(input_shape0).AppendInputSymbolTensor(input_shape1).OutputNum(1).Build(); \
    ASSERT_TRUE(func != nullptr);                                                                                 \
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);                                                            \
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_output_shape);                                      \
  }

#define RUN_ClipByValue_TEST(input_shape0, input_shape1, input_shape2, expect_output_shape, exp_status) \
  {                                                                                                     \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                                       \
    auto infer_context = builder.AppendInputSymbolTensor(input_shape0)                                  \
                             .AppendInputSymbolTensor(input_shape1)                                     \
                             .AppendInputSymbolTensor(input_shape2)                                     \
                             .OutputNum(1)                                                              \
                             .Build();                                                                  \
    ASSERT_TRUE(func != nullptr);                                                                       \
    ASSERT_EQ(func(infer_context), exp_status);                                                         \
    if (exp_status == ge::GRAPH_SUCCESS) {                                                              \
      ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_output_shape);                          \
    }                                                                                                   \
  }

#define EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, exp_status)             \
  {                                                                                                      \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                                        \
    auto op_descPtr = builder.GetOrCreateOpDescPtr();                                                    \
    for (auto &shape : input_shapes) {                                                                   \
      op_descPtr->AddInputDesc(GeTensorDesc());                                                          \
      (void)shape;                                                                                       \
    }                                                                                                    \
    for (auto &tensor : data_depends) {                                                                  \
      op_descPtr->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));                            \
      (void)tensor;                                                                                      \
    }                                                                                                    \
                                                                                                         \
    for (auto &shape : input_shapes) {                                                                   \
      builder.AppendInputSymbolTensor(shape);                                                            \
    }                                                                                                    \
    for (auto &tensor : data_depends) {                                                                  \
      builder.AppendInputSymbolTensor(tensor);                                                           \
    }                                                                                                    \
                                                                                                         \
    auto infer_context = builder.OutputNum(output_shapes.size()).Build();                                \
    auto func = GetInferFunc(infer_context->GetNodeType());                                              \
    ASSERT_TRUE(func != nullptr);                                                                        \
    ASSERT_EQ(func(infer_context), exp_status);                                                          \
    if (exp_status == ge::GRAPH_SUCCESS) {                                                               \
      for (size_t i = 0; i < output_shapes.size(); i++) {                                                \
        ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDimNum(), output_shapes.at(i).GetDimNum()); \
        for (size_t j = 0; j < infer_context->GetOutputSymbolShape(i)->GetDimNum(); j++) {               \
          ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDim(j), output_shapes.at(i).GetDim(j));   \
        }                                                                                                \
      }                                                                                                  \
    }                                                                                                    \
  }

#define RUN_REDUCE_TEST(input_shape, symbol_axes, keep_dims, expect_output_shape, status)       \
  {                                                                                             \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                               \
    auto op_descPtr = builder.GetOrCreateOpDescPtr();                                           \
    op_descPtr->AppendIrAttrName("keep_dims");                                                  \
    AttrUtils::SetBool(op_descPtr, "keep_dims", keep_dims);                                     \
    op_descPtr->AddInputDesc(GeTensorDesc());                                                   \
    op_descPtr->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));                     \
    auto infer_context = builder.AppendInputSymbolTensor(input_shape)                           \
                             .AppendInputSymbolTensor(gert::SymbolShape({}), true, symbol_axes) \
                             .OutputNum(1)                                                      \
                             .Build();                                                          \
    ASSERT_TRUE(func != nullptr);                                                               \
    ASSERT_EQ(func(infer_context), status);                                                     \
    if (status == ge::GRAPH_SUCCESS) {                                                          \
      ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_output_shape);                  \
    }                                                                                           \
  }

#define RUN_REDUCE_D_TEST(input_shape, axes, keep_dims, expect_output_shape, status)        \
  {                                                                                         \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                           \
    auto op_descPtr = builder.GetOrCreateOpDescPtr();                                       \
    op_descPtr->AppendIrAttrName("axes");                                                   \
    AttrUtils::SetListInt(op_descPtr, "axes", axes);                                        \
    op_descPtr->AppendIrAttrName("keep_dims");                                              \
    AttrUtils::SetBool(op_descPtr, "keep_dims", keep_dims);                                 \
    auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build(); \
    ASSERT_TRUE(func != nullptr);                                                           \
    ASSERT_EQ(func(infer_context), status);                                                 \
    if (status == ge::GRAPH_SUCCESS) {                                                      \
      ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_output_shape);              \
    }                                                                                       \
  }

#define RUN_LPNORMV2_TEST(input_shape, axes, keepdim, expect_output_shape, status)          \
  {                                                                                         \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                           \
    auto op_descPtr = builder.GetOrCreateOpDescPtr();                                       \
    op_descPtr->AppendIrAttrName("p");                                                      \
    AttrUtils::SetFloat(op_descPtr, "p", 2.0f);                                             \
    op_descPtr->AppendIrAttrName("axes");                                                   \
    AttrUtils::SetListInt(op_descPtr, "axes", axes);                                        \
    op_descPtr->AppendIrAttrName("keepdim");                                                \
    AttrUtils::SetBool(op_descPtr, "keepdim", keepdim);                                     \
    op_descPtr->AppendIrAttrName("epsilon");                                                \
    AttrUtils::SetFloat(op_descPtr, "epsilon", 1e-12f);                                     \
    auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build(); \
    ASSERT_TRUE(func != nullptr);                                                           \
    ASSERT_EQ(func(infer_context), status);                                                 \
    if (status == ge::GRAPH_SUCCESS) {                                                      \
      ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_output_shape);              \
    }                                                                                       \
  }

#define EXPECT_RUN_UNPACK_TEST(input_shapes, attr_value, output_shapes, exp_status)                      \
  {                                                                                                      \
    InferSymbolShapeContextTestBuilder builder(op_type, op_name);                                        \
    auto op_descPtr = builder.GetOrCreateOpDescPtr();                                                    \
    op_descPtr->AppendIrAttrName("num");                                                                 \
    AttrUtils::SetInt(op_descPtr, "num", static_cast<int64_t>(output_shapes.size()));                    \
    op_descPtr->AppendIrAttrName(attr_name);                                                             \
    AttrUtils::SetInt(op_descPtr, attr_name, attr_value);                                                \
    op_descPtr->AddDynamicInputDesc("x", input_shapes.size(), true);                                     \
    for (auto &shape : input_shapes) {                                                                   \
      builder.AppendInputSymbolTensor(shape);                                                            \
    }                                                                                                    \
    auto infer_context = builder.OutputNum(output_shapes.size()).Build();                                \
    auto func = GetInferFunc(infer_context->GetNodeType());                                              \
    ASSERT_TRUE(func != nullptr);                                                                        \
    ASSERT_EQ(func(infer_context), exp_status);                                                          \
    if (exp_status == ge::GRAPH_SUCCESS) {                                                               \
      for (size_t i = 0; i < output_shapes.size(); i++) {                                                \
        ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDimNum(), output_shapes.at(i).GetDimNum()); \
        for (size_t j = 0; j < infer_context->GetOutputSymbolShape(i)->GetDimNum(); j++) {               \
          ASSERT_EQ(infer_context->GetOutputSymbolShape(i)->GetDim(j), output_shapes.at(i).GetDim(j));   \
        }                                                                                                \
      }                                                                                                  \
    }                                                                                                    \
  }

static void TestForSoftmax(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 4));
  auto input_shape0 = gert::SymbolShape({s0, s1, s2, s3});
  auto input_shape1 = gert::SymbolShape({s1, s2, s3, s4});
  InferSymbolShapeContextTestBuilder builder(op_type, op_name);
  auto infer_context =
      builder.AppendInputSymbolTensor(input_shape0).AppendInputSymbolTensor(input_shape1).OutputNum(2).Build();
  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expect_shape = gert::SymbolShape({sym::Max(s0, s1), sym::Max(s1, s2), sym::Max(s2, s3), sym::Max(s3, s4)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftmaxCrossEntropyWithLogits) {
  TestForSoftmax("softmaxCrossEntropyWithLogits", "SoftmaxCrossEntropyWithLogits");
}

static void TestForSoftmaxbig(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 4));
  auto input_shape0 = gert::SymbolShape({s1, s2, s3, s4});
  auto input_shape1 = gert::SymbolShape({s0, s1, s2, s3});
  InferSymbolShapeContextTestBuilder builder(op_type, op_name);
  auto infer_context =
      builder.AppendInputSymbolTensor(input_shape0).AppendInputSymbolTensor(input_shape1).OutputNum(2).Build();
  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expect_shape = gert::SymbolShape({sym::Max(s1, s0), sym::Max(s2, s1), sym::Max(s3, s2), sym::Max(s4, s3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftmaxCrossEntropyWithLogitsbig) {
  TestForSoftmaxbig("softmaxCrossEntropyWithLogits", "SoftmaxCrossEntropyWithLogits");
}

static void TestForSoftmax2(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto input_shape0 = gert::SymbolShape({s0, s1});
  auto input_shape1 = gert::SymbolShape({s1, s2});
  auto input_shape2 = gert::SymbolShape({s1});
  InferSymbolShapeContextTestBuilder builder(op_type, op_name);
  auto infer_context =
      builder.AppendInputSymbolTensor(input_shape0).AppendInputSymbolTensor(input_shape1).OutputNum(2).Build();
  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({sym::Max(s0, s1)}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({sym::Max(s0, s1), sym::Max(s1, s2)}));
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftmaxCrossEntropyWithLogits2) {
  TestForSoftmax2("softmaxCrossEntropyWithLogits", "SoftmaxCrossEntropyWithLogits");
}

static void TestForSoftmax2big(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto input_shape0 = gert::SymbolShape({s1, s2});
  auto input_shape1 = gert::SymbolShape({s0, s1});
  auto input_shape2 = gert::SymbolShape({s1});
  InferSymbolShapeContextTestBuilder builder(op_type, op_name);
  auto infer_context =
      builder.AppendInputSymbolTensor(input_shape0).AppendInputSymbolTensor(input_shape1).OutputNum(2).Build();
  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({sym::Max(s1, s0)}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({sym::Max(s1, s0), sym::Max(s2, s1)}));
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftmaxCrossEntropyWithLogits2big) {
  TestForSoftmax2big("softmaxCrossEntropyWithLogits", "SoftmaxCrossEntropyWithLogits");
}

static void TestForElementWise(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto input_shape0 = gert::SymbolShape({s0, s1});
  InferSymbolShapeContextTestBuilder builder(op_type, op_name);
  auto infer_context = builder.AppendInputSymbolTensor(input_shape0).OutputNum(1).Build();
  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRelu) {
  TestForElementWise("relu1", "Relu");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForHcomAllReduce) {
  TestForElementWise("hcomAllReduce", "HcomAllReduce");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSigmoidGrad) {
  TestForElementWise("sigmoidGrad", "SigmoidGrad");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIsNan) {
  TestForElementWise("isnan", "IsNan");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSign) {
  TestForElementWise("sign", "Sign");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForExp) {
  TestForElementWise("exp", "Exp");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForZerosLike) {
  TestForElementWise("zerosLike", "ZerosLike");
}

/**
 * 测试场景：OnesLike 单输入、单输出的符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForOnesLike) {
  TestForElementWise("onesLike", "OnesLike");
}

/**
 * 测试场景：ReverseV2 沿 axis 反转元素时的符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReverseV2) {
  TestForElementWise("reverseV2", "ReverseV2");
}

/**
 * 测试场景：Tril 取矩阵下三角部分时的符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTril) {
  TestForElementWise("tril", "Tril");
}

/**
 * 测试场景：Triu 取矩阵上三角部分时的符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTriu) {
  TestForElementWise("triu", "Triu");
}

/**
 * 测试场景：Bucketize 根据边界分桶时的符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBucketize) {
  TestForElementWise("bucketize", "Bucketize");
}

/**
 * 测试场景：CheckNumerics 校验 NaN/Inf 时的符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForCheckNumerics) {
  TestForElementWise("checkNumerics", "CheckNumerics");
}

/**
 * 测试场景：LinearIndex 把多维索引转线性索引的符号 Shape 推导，combine 展平输出。
 * 测试输入：indices=[B,S]，shape 为 [2]，combine=true。
 * 期望输出：index=[B*S]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLinearIndex) {
  const auto func = GetInferFunc("LinearIndex");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto indices_shape = gert::SymbolShape({b, s});
  const auto shape_shape = gert::SymbolShape({Symbol(2)});
  InferSymbolShapeContextTestBuilder builder("LinearIndex", "linear_index");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  op_desc->AppendIrAttrName("combine");
  ge::AttrUtils::SetInt(op_desc, "axis", -1);
  ge::AttrUtils::SetBool(op_desc, "combine", true);
  auto infer_context =
      builder.AppendInputSymbolTensor(indices_shape).AppendInputSymbolTensor(shape_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b * s}));
}

/**
 * 测试场景：IRFFT 逆实数傅里叶变换的符号 Shape 推导，输出最后一维由 fft_length 决定。
 * 测试输入：x=[B,N]，fft_length 为单元素常量 [L]。
 * 期望输出：y=[B,L]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIRFFT) {
  const auto func = GetInferFunc("IRFFT");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto n = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto x_shape = gert::SymbolShape({b, n});
  const auto fft_length_shape = gert::SymbolShape({Symbol(1)});
  const std::vector<Expression> fft_length = {Symbol(5)};
  InferSymbolShapeContextTestBuilder builder("IRFFT", "irfft");
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(fft_length_shape, true, &fft_length)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, Symbol(5)}));
}

/**
 * 测试场景：RFFT 正向实数傅里叶变换的符号 Shape 推导，输出最后一维为 fft_length/2+1。
 * 测试输入：input=[B,N]，fft_length 为单元素常量 [10]。
 * 期望输出：y=[B,6]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRFFT) {
  const auto func = GetInferFunc("RFFT");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto n = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto input_shape = gert::SymbolShape({b, n});
  const auto fft_length_shape = gert::SymbolShape({Symbol(1)});
  const std::vector<Expression> fft_length = {Symbol(10)};
  InferSymbolShapeContextTestBuilder builder("RFFT", "rfft");
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(fft_length_shape, true, &fft_length)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, Symbol(6)}));
}

/**
 * 测试场景：RandomStandardNormal 输出 Shape 由 shape 输入的常量决定。
 * 测试输入：shape 的 SymbolicValue 为 [2,3,4]。
 * 期望输出：y 的符号 Shape 为 [2,3,4]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRandomStandardNormal) {
  const auto func = GetInferFunc("RandomStandardNormal");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("RandomStandardNormal", "random_standard_normal");
  const auto s2 = Symbol(2);
  const auto s3 = Symbol(3);
  const auto s4 = Symbol(4);
  const std::vector<Expression> shape_value = {s2, s3, s4};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &shape_value).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s2, s3, s4}));
}

/**
 * 测试场景：SegmentSum 沿段求和的符号 Shape 推导，输出首维为 max(segment_ids)+1。
 * 测试输入：x=[N,D]，segment_ids 的最大值为 3。
 * 期望输出：y=[4,D]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSegmentSum) {
  const auto func = GetInferFunc("SegmentSum");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 0));
  const auto d = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto x_shape = gert::SymbolShape({n, d});
  const auto segment_ids_shape = gert::SymbolShape({Symbol(6)});
  const std::vector<Expression> segment_ids = {Symbol(0), Symbol(1), Symbol(1), Symbol(2), Symbol(2), Symbol(3)};
  InferSymbolShapeContextTestBuilder builder("SegmentSum", "segment_sum");
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(segment_ids_shape, true, &segment_ids)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(4), d}));
}

/**
 * 测试场景：ScatterElementsV2 用 indices/updates 更新 var 时的符号 Shape 透传推导。
 * 测试输入：var 的符号 Shape 为 [s0,s1]。
 * 期望输出：var 的符号 Shape 与输入 var 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForScatterElementsV2) {
  TestForElementWise("scatterElementsV2", "ScatterElementsV2");
}

/**
 * 测试场景：Sort 沿 axis 排序后的双输出符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [B,S]。
 * 期望输出：y1 和 y2 的符号 Shape 均为 [B,S]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSort) {
  const auto func = GetInferFunc("Sort");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto x_shape = gert::SymbolShape({b, s});
  InferSymbolShapeContextTestBuilder builder("Sort", "sort");
  auto infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), x_shape);
}

/**
 * 测试场景：SortWithIndex 沿 axis 排序后的双输出符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [B,S]，index 的符号 Shape 为 [B,S]。
 * 期望输出：y 和 sorted_index 的符号 Shape 均为 [B,S]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSortWithIndex) {
  const auto func = GetInferFunc("SortWithIndex");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto x_shape = gert::SymbolShape({b, s});
  const auto index_shape = gert::SymbolShape({b, s});
  InferSymbolShapeContextTestBuilder builder("SortWithIndex", "sort_with_index");
  auto infer_context =
      builder.AppendInputSymbolTensor(x_shape).AppendInputSymbolTensor(index_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), x_shape);
}

/**
 * 测试场景：SparseSegmentMean 沿稀疏段聚合后的符号 Shape 推导。
 * 测试输入：x=[N,D]，indices 与 segment_ids 为长度 6 的常量，segment_ids 最大值为 3。
 * 期望输出：y=[4,D]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSparseSegmentMean) {
  const auto func = GetInferFunc("SparseSegmentMean");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 0));
  const auto d = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto x_shape = gert::SymbolShape({n, d});
  const auto indices_shape = gert::SymbolShape({Symbol(6)});
  const auto segment_ids_shape = gert::SymbolShape({Symbol(6)});
  const std::vector<Expression> segment_ids = {Symbol(0), Symbol(1), Symbol(1), Symbol(2), Symbol(2), Symbol(3)};
  InferSymbolShapeContextTestBuilder builder("SparseSegmentMean", "sparse_segment_mean");
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(indices_shape)
                           .AppendInputSymbolTensor(segment_ids_shape, true, &segment_ids)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(4), d}));
}

/**
 * 测试场景：SparseTensorDenseMatMul 稀疏矩阵与稠密矩阵相乘的符号 Shape 推导。
 * 测试输入：x1_shape 常量 [3,8]，x2=[K,N]，adjoint_a/adjoint_b 均为 false。
 * 期望输出：y=[3,N]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSparseTensorDenseMatMul) {
  const auto func = GetInferFunc("SparseTensorDenseMatMul");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto k = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(3, 0));
  const auto n = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(3, 1));
  const auto x1_indices_shape = gert::SymbolShape({Symbol(5), Symbol(2)});
  const auto x1_values_shape = gert::SymbolShape({Symbol(5)});
  const auto x1_shape_shape = gert::SymbolShape({Symbol(2)});
  const auto x2_shape = gert::SymbolShape({k, n});
  const std::vector<Expression> x1_shape_value = {Symbol(3), Symbol(8)};
  InferSymbolShapeContextTestBuilder builder("SparseTensorDenseMatMul", "sparse_tensor_dense_mat_mul");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("adjoint_a");
  op_desc->AppendIrAttrName("adjoint_b");
  ge::AttrUtils::SetBool(op_desc, "adjoint_a", false);
  ge::AttrUtils::SetBool(op_desc, "adjoint_b", false);
  auto infer_context = builder.AppendInputSymbolTensor(x1_indices_shape)
                           .AppendInputSymbolTensor(x1_values_shape)
                           .AppendInputSymbolTensor(x1_shape_shape, true, &x1_shape_value)
                           .AppendInputSymbolTensor(x2_shape)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(3), n}));
}

/**
 * 测试场景：TransformBiasRescaleQkv 偏置重缩放后的三输出符号 Shape 推导。
 * 测试输入：qkv=[B,T,D]，num_heads=4。
 * 期望输出：q/k/v 均为 [B,4,T,D/3/4]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTransformBiasRescaleQkv) {
  const auto func = GetInferFunc("TransformBiasRescaleQkv");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto t = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 1));
  const auto d = shape_env.CreateSymbol(24, MakeShared<InputShapeSource>(0, 2));
  const auto qkv_shape = gert::SymbolShape({b, t, d});
  const auto qkv_bias_shape = gert::SymbolShape({d});
  InferSymbolShapeContextTestBuilder builder("TransformBiasRescaleQkv", "transform_bias_rescale_qkv");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_heads");
  ge::AttrUtils::SetInt(op_desc, "num_heads", 4);
  auto infer_context =
      builder.AppendInputSymbolTensor(qkv_shape).AppendInputSymbolTensor(qkv_bias_shape).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expected = gert::SymbolShape({b, Symbol(4), t, d / Symbol(3) / Symbol(4)});
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), expected);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), expected);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(2), expected);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSquare) {
  TestForElementWise("square", "Square");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForErf) {
  TestForElementWise("erf", "Erf");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReciprocal) {
  TestForElementWise("reciprocal", "Reciprocal");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLeakyRelu) {
  TestForElementWise("leakyRelu", "LeakyRelu");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLeakyElu) {
  TestForElementWise("Elu", "Elu");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRsqrtGrad) {
  TestForElementWise("rsqrtgrad", "RsqrtGrad");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMuls) {
  TestForElementWise("muls", "Muls");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTanh) {
  TestForElementWise("tanh", "Tanh");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIsFinite) {
  TestForElementWise("isFinite", "IsFinite");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStopGradient) {
  TestForElementWise("stopGradient", "StopGradient");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLog) {
  TestForElementWise("log", "Log");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLog1p) {
  TestForElementWise("log1p", "Log1p");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftmaxGradExt) {
  TestForElementWise("softmaxGradExt", "SoftmaxGradExt");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGelu) {
  TestForElementWise("gelu", "Gelu");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFusedMulAddN) {
  TestForElementWise("fusedMulAddN", "FusedMulAddN");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForInplaceIndexAdd) {
  TestForElementWise("inplaceIndexAdd", "InplaceIndexAdd");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForViewCopy) {
  TestForElementWise("viewCopy", "ViewCopy");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForCos) {
  TestForElementWise("cos", "Cos");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForScatterElements) {
  TestForElementWise("scatterElements", "ScatterElements");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSwish) {
  TestForElementWise("swish", "Swish");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSin) {
  TestForElementWise("sin", "Sin");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMaskedFill) {
  TestForElementWise("maskedFill", "MaskedFill");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForCeil) {
  TestForElementWise("ceil", "Ceil");
}

static void TestForBroadCast(const std::string &op_name, const std::string &op_type) {
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 3));
    auto kOne = ge::Symbol(1);
    auto kTwo = ge::Symbol(2);

    auto func = GetInferFunc(op_type);
    ASSERT_TRUE(func != nullptr);
    // Test cases
    RUN_BROADCAST_TEST(gert::SymbolShape({s0, s0}), gert::SymbolShape({s0, s0}),

                       gert::SymbolShape({s0, s0}));  // {s0, s0} {s0, s0} -> {s0, s0}

    RUN_BROADCAST_TEST(gert::SymbolShape({kOne, s0}), gert::SymbolShape({s0, kOne}),
                       gert::SymbolShape({s0, s0}));  // broadcast {1, s0} {s0, 1} -> {s0, s0}

    RUN_BROADCAST_TEST(gert::SymbolShape({kOne, s0}), gert::SymbolShape({s0, kOne, s0}),
                       gert::SymbolShape({s0, kOne, s0}));  // broadcast {1, s0} {s0, 1, s0} -> {s0, 1, s0}

    RUN_BROADCAST_TEST(gert::SymbolShape({s2, s1, s0}), gert::SymbolShape({s0}),
                       gert::SymbolShape({s2, s1, s0}));  // broadcast {s2, s1, s0} {s0} -> {s2, s1, s0}

    RUN_BROADCAST_TEST(gert::SymbolShape({s3, s2, kOne, s0}), gert::SymbolShape({kOne, s0}),
                       gert::SymbolShape({s3, s2, kOne, s0}));  // broadcast {s2, s1, s0} {s0} -> {s2, s1, s0}

    RUN_BROADCAST_TEST(gert::SymbolShape({s3, s2, kOne, s0}), gert::SymbolShape(),
                       gert::SymbolShape({s3, s2, kOne, s0}));  // broadcast {s3, s2, 1, s0} {} -> {s3, s2, 1, s0}

    // broadcast {10, 1, 9} {10, 7, 1} -> {10, 7, 9}
    RUN_BROADCAST_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(1), ge::Symbol(9)}),
                       gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(1)}),
                       gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);

    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
    auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));

    auto kOne = ge::Symbol(1);
    auto kThree = ge::Symbol(3);

    auto func = GetInferFunc(op_type);
    ASSERT_TRUE(func != nullptr);

    RUN_BROADCAST_TEST(gert::SymbolShape({s0, s1, s2, kThree}), gert::SymbolShape({s3, s4, kOne, s5}),
                       gert::SymbolShape({s0, s4, s2, kThree}));

    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 3);
    const std::set<std::string> expect_guard = {"ExpectEq(1, s1)", "ExpectEq(1, s3)", "ExpectEq(3, s5)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end());
    }
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMul) {
  TestForBroadCast("mul", "Mul");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAdd) {
  TestForBroadCast("add", "Add");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAddV2) {
  TestForBroadCast("addV2", "AddV2");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSub) {
  TestForBroadCast("sub", "Sub");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRealDiv) {
  TestForBroadCast("realdiv", "RealDiv");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIndexByTensor) {
  const auto func = GetInferFunc("IndexByTensor");
  ASSERT_TRUE(func != nullptr);
  const auto x0 = Symbol("x0");
  const auto x1 = Symbol("x1");
  const auto x2 = Symbol("x2");
  const auto x3 = Symbol("x3");
  const auto i0 = Symbol("i0");
  const auto i1 = Symbol("i1");

  InferSymbolShapeContextTestBuilder builder("IndexByTensor", "index_by_tensor");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("indices_mask");
  op_desc->AppendIrInput("x", kIrInputRequired);
  op_desc->AppendIrInput("indices", kIrInputDynamic);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddDynamicInputDesc("indices", 2U, true);
  AttrUtils::SetListInt(op_desc, "indices_mask", {0, 1, 1});
  auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({x0, x1, x2, x3}))
                     .AppendInputSymbolTensor(gert::SymbolShape({i0, i1}))
                     .AppendInputSymbolTensor(gert::SymbolShape({i1}))
                     .OutputNum(1U)
                     .Build();
  ASSERT_EQ(func(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{x0, i0, i1, x3}));

  // A short mask leaves the uncovered trailing dimensions unindexed.
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("indices_mask");
  op_desc->AppendIrInput("x", kIrInputRequired);
  op_desc->AppendIrInput("indices", kIrInputDynamic);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddDynamicInputDesc("indices", 1U, true);
  AttrUtils::SetListInt(op_desc, "indices_mask", {1});
  context = builder.AppendInputSymbolTensor(gert::SymbolShape({x0, x1}))
                .AppendInputSymbolTensor(gert::SymbolShape({i0}))
                .OutputNum(1U)
                .Build();
  ASSERT_EQ(func(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)), (std::vector<Expression>{i0, x1}));

  // An empty mask with no indices is an identity on x.
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("indices_mask");
  op_desc->AppendIrInput("x", kIrInputRequired);
  op_desc->AppendIrInput("indices", kIrInputDynamic);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddDynamicInputDesc("indices", 0U, true);
  AttrUtils::SetListInt(op_desc, "indices_mask", {});
  context = builder.AppendInputSymbolTensor(gert::SymbolShape({x0, x1})).OutputNum(1U).Build();
  ASSERT_EQ(func(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)), (std::vector<Expression>{x0, x1}));

  // A mask longer than x rank and a mismatched index count are rejected.
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("indices_mask");
  op_desc->AppendIrInput("x", kIrInputRequired);
  op_desc->AppendIrInput("indices", kIrInputDynamic);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddDynamicInputDesc("indices", 1U, true);
  AttrUtils::SetListInt(op_desc, "indices_mask", {1, 0, 0});
  context = builder.AppendInputSymbolTensor(gert::SymbolShape({x0, x1}))
                .AppendInputSymbolTensor(gert::SymbolShape({i0}))
                .OutputNum(1U)
                .Build();
  EXPECT_EQ(func(context), UNSUPPORTED);

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("indices_mask");
  op_desc->AppendIrInput("x", kIrInputRequired);
  op_desc->AppendIrInput("indices", kIrInputDynamic);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddDynamicInputDesc("indices", 2U, true);
  AttrUtils::SetListInt(op_desc, "indices_mask", {1});
  context = builder.AppendInputSymbolTensor(gert::SymbolShape({x0, x1}))
                .AppendInputSymbolTensor(gert::SymbolShape({i0}))
                .AppendInputSymbolTensor(gert::SymbolShape({i1}))
                .OutputNum(1U)
                .Build();
  EXPECT_EQ(func(context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMoeRouting) {
  const auto func_v2 = GetInferFunc("MoeInitRoutingV2");
  const auto func_v3 = GetInferFunc("MoeInitRoutingV3");
  ASSERT_TRUE(func_v2 != nullptr);
  ASSERT_TRUE(func_v3 != nullptr);
  const auto n = Symbol("n");
  const auto h = Symbol("h");
  const auto k = Symbol("k");

  InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV2", "moe_init_v2");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  for (const auto &name :
       {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "count_flag", "before_capacity_flag"}) {
    op_desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(op_desc, "active_num", 8);
  AttrUtils::SetInt(op_desc, "expert_capacity", 4);
  AttrUtils::SetInt(op_desc, "expert_num", 2);
  AttrUtils::SetInt(op_desc, "drop_pad_mode", 0);
  AttrUtils::SetInt(op_desc, "count_flag", 1);
  AttrUtils::SetBool(op_desc, "before_capacity_flag", false);
  auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                     .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                     .OutputNum(3U)
                     .Build();
  ASSERT_EQ(func_v2(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{sym::Min(n * k, Symbol(8)), h}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(1)), (std::vector<Expression>{n * k}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(2)), (std::vector<Expression>{Symbol(2)}));

  InferSymbolShapeContextTestBuilder builder_v3("MoeInitRoutingV3", "moe_init_v3");
  op_desc = builder_v3.GetOrCreateOpDescPtr();
  for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                           "count_flag", "quant_mode", "expert_range"}) {
    op_desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(op_desc, "active_num", 8);
  AttrUtils::SetInt(op_desc, "expert_capacity", 4);
  AttrUtils::SetInt(op_desc, "expert_num", 2);
  AttrUtils::SetInt(op_desc, "drop_pad_mode", 0);
  AttrUtils::SetInt(op_desc, "expert_token_num_type", 2);
  AttrUtils::SetBool(op_desc, "count_flag", true);
  AttrUtils::SetInt(op_desc, "quant_mode", 11);
  AttrUtils::SetListInt(op_desc, "expert_range", {0, 2});
  context = builder_v3.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                .OutputNum(4U)
                .Build();
  ASSERT_EQ(func_v3(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{sym::Min(n * k, Symbol(8)), h}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(1)), (std::vector<Expression>{n * k}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(2)),
            (std::vector<Expression>{Symbol(2), Symbol(2)}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(3)),
            (std::vector<Expression>{n * k, sym::Ceiling(h / Symbol(256)), Symbol(2)}));

  // FP4 uses active rows and one scale value per 64 hidden elements, regardless of drop-pad mode.
  builder_v3.Destroy();
  op_desc = builder_v3.GetOrCreateOpDescPtr();
  for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                           "count_flag", "quant_mode", "expert_range"}) {
    op_desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(op_desc, "active_num", 8);
  AttrUtils::SetInt(op_desc, "expert_capacity", 4);
  AttrUtils::SetInt(op_desc, "expert_num", 2);
  AttrUtils::SetInt(op_desc, "drop_pad_mode", 1);
  AttrUtils::SetInt(op_desc, "expert_token_num_type", 0);
  AttrUtils::SetBool(op_desc, "count_flag", false);
  AttrUtils::SetInt(op_desc, "quant_mode", 9);
  AttrUtils::SetListInt(op_desc, "expert_range", {0, 2});
  context = builder_v3.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                .OutputNum(4U)
                .Build();
  ASSERT_EQ(func_v3(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol(2), Symbol(4), h}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(1)), (std::vector<Expression>{n * k}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(3)),
            (std::vector<Expression>{sym::Min(n * k, Symbol(8)), sym::Ceiling(h / Symbol(64)), Symbol(2)}));

  // V2 drop-pad additionally exposes before-capacity counts.
  InferSymbolShapeContextTestBuilder builder_v2_drop("MoeInitRoutingV2", "moe_init_v2_drop");
  op_desc = builder_v2_drop.GetOrCreateOpDescPtr();
  for (const auto &name :
       {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "count_flag", "before_capacity_flag"}) {
    op_desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(op_desc, "active_num", 8);
  AttrUtils::SetInt(op_desc, "expert_capacity", 4);
  AttrUtils::SetInt(op_desc, "expert_num", 2);
  AttrUtils::SetInt(op_desc, "drop_pad_mode", 1);
  AttrUtils::SetInt(op_desc, "count_flag", 0);
  AttrUtils::SetBool(op_desc, "before_capacity_flag", true);
  context = builder_v2_drop.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                .OutputNum(4U)
                .Build();
  ASSERT_EQ(func_v2(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol(2), Symbol(4), h}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(1)), (std::vector<Expression>{n * k}));
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(3)), (std::vector<Expression>{Symbol(2)}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMoeFinalizeRoutingV2) {
  const auto func = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_TRUE(func != nullptr);
  const auto rows = Symbol("rows");
  const auto h = Symbol("h");

  InferSymbolShapeContextTestBuilder builder("MoeFinalizeRoutingV2", "moe_finalize_v2");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("drop_pad_mode");
  AttrUtils::SetInt(op_desc, "drop_pad_mode", 0);
  auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({rows, h}))
                     .AppendInputSymbolTensor(gert::SymbolShape({rows}))
                     .OutputNum(1U)
                     .Build();
  ASSERT_EQ(func(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)), (std::vector<Expression>{rows, h}));

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("drop_pad_mode");
  AttrUtils::SetInt(op_desc, "drop_pad_mode", 1);
  context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol("experts"), Symbol("capacity"), h}))
                .AppendInputSymbolTensor(gert::SymbolShape({rows}))
                .OutputNum(1U)
                .Build();
  ASSERT_EQ(func(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)), (std::vector<Expression>{rows, h}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMoeFinalizeRoutingV2InvalidPaths) {
  const auto func = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_TRUE(func != nullptr);
  const auto rows = Symbol("rows");
  const auto h = Symbol("h");
  // attr index 4 is expert_num_per_row in the registered attribute list.
  const auto run = [&](const gert::SymbolShape &expanded_x, const gert::SymbolShape &row_idx,
                       const std::vector<gert::SymbolShape> &optional_inputs, const int64_t drop_pad_mode,
                       const int64_t expert_num_per_row, const graphStatus expected, const char *name) {
    InferSymbolShapeContextTestBuilder builder("MoeFinalizeRoutingV2", name);
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &attr_name : {"drop_pad_mode", "expert_num_per_row_dummy1", "expert_num_per_row_dummy2",
                                  "expert_num_per_row_dummy3", "expert_num_per_row"}) {
      op_desc->AppendIrAttrName(attr_name);
    }
    AttrUtils::SetInt(op_desc, "drop_pad_mode", drop_pad_mode);
    AttrUtils::SetInt(op_desc, "expert_num_per_row_dummy1", 0);
    AttrUtils::SetInt(op_desc, "expert_num_per_row_dummy2", 0);
    AttrUtils::SetInt(op_desc, "expert_num_per_row_dummy3", 0);
    AttrUtils::SetInt(op_desc, "expert_num_per_row", expert_num_per_row);
    builder.AppendInputSymbolTensor(expanded_x);
    builder.AppendInputSymbolTensor(row_idx);
    for (const auto &shape : optional_inputs) {
      builder.AppendInputSymbolTensor(shape);
    }
    auto context = builder.OutputNum(1U).Build();
    EXPECT_EQ(func(context), expected) << "case: " << name;
  };

  // Row index must stay 1-D.
  run(gert::SymbolShape({rows, h}), gert::SymbolShape({rows, h}), {}, 0, 1, UNSUPPORTED, "moe_finalize_row_idx_rank");
  // drop_pad_mode out of range [0, 3].
  run(gert::SymbolShape({rows, h}), gert::SymbolShape({rows}), {}, 4, 1, UNSUPPORTED, "moe_finalize_bad_mode");
  // Non-positive expert_num_per_row (attr index 4).
  run(gert::SymbolShape({rows, h}), gert::SymbolShape({rows}), {}, 0, 0, UNSUPPORTED, "moe_finalize_bad_k");
  // Dropless mode (0/2) requires a 2-D expanded_x.
  run(gert::SymbolShape({Symbol("experts"), Symbol("cap"), h}), gert::SymbolShape({rows}), {}, 2, 1, UNSUPPORTED,
      "moe_finalize_dropless_rank");
  // Drop-pad mode (1/3) requires a 3-D expanded_x.
  run(gert::SymbolShape({rows, h}), gert::SymbolShape({rows}), {}, 1, 1, UNSUPPORTED, "moe_finalize_drop_pad_rank");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMoeRoutingV3InvalidAttrs) {
  const auto n = Symbol("n");
  const auto h = Symbol("h");
  const auto k = Symbol("k");
  const auto func = GetInferFunc("MoeInitRoutingV3");
  ASSERT_TRUE(func != nullptr);
  const auto run = [&](const int64_t drop_pad_mode, const int64_t expert_token_num_type, const graphStatus expected,
                       const char *name) {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV3", name);
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &attr_name :
         {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type"}) {
      op_desc->AppendIrAttrName(attr_name);
    }
    AttrUtils::SetInt(op_desc, "active_num", 8);
    AttrUtils::SetInt(op_desc, "expert_capacity", 4);
    AttrUtils::SetInt(op_desc, "expert_num", 2);
    AttrUtils::SetInt(op_desc, "drop_pad_mode", drop_pad_mode);
    AttrUtils::SetInt(op_desc, "expert_token_num_type", expert_token_num_type);
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .OutputNum(3)
                       .Build();
    EXPECT_EQ(func(context), expected) << "case: " << name;
  };

  run(2, 0, UNSUPPORTED, "moe_v3_bad_drop_pad_mode");
  run(0, 3, UNSUPPORTED, "moe_v3_bad_token_num_type");
  run(1, 2, GRAPH_SUCCESS, "moe_v3_drop_pad_expert_token");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMoeRoutingInvalidPaths) {
  const auto n = Symbol("n");
  const auto h = Symbol("h");
  const auto k = Symbol("k");

  // Invalid input ranks and cross-input dimensions are rejected before attributes are read.
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV2", "moe_bad_rank");
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .OutputNum(3)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV2")(context), UNSUPPORTED);
  }
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV2", "moe_bad_relation");
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({Symbol(3), k}))
                       .OutputNum(3)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV2")(context), UNSUPPORTED);
  }
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV2", "moe_bad_drop_pad");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &name :
         {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "count_flag", "before_capacity_flag"}) {
      op_desc->AppendIrAttrName(name);
    }
    AttrUtils::SetInt(op_desc, "active_num", 8);
    AttrUtils::SetInt(op_desc, "expert_capacity", 4);
    AttrUtils::SetInt(op_desc, "expert_num", 2);
    AttrUtils::SetInt(op_desc, "drop_pad_mode", 2);
    AttrUtils::SetInt(op_desc, "count_flag", 0);
    AttrUtils::SetBool(op_desc, "before_capacity_flag", false);
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .OutputNum(3)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV2")(context), UNSUPPORTED);
  }
  // Missing attributes use defaults, and missing output slots are tolerated by SetShape.
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV2", "moe_default_attrs");
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .OutputNum(1)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV2")(context), GRAPH_SUCCESS);
  }

  // V3 count output and quantization modes which are distinct in the host implementation.
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV3", "moe_v3_count_1d");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                             "count_flag", "quant_mode", "expert_range"}) {
      op_desc->AppendIrAttrName(name);
    }
    AttrUtils::SetInt(op_desc, "active_num", 8);
    AttrUtils::SetInt(op_desc, "expert_capacity", 4);
    AttrUtils::SetInt(op_desc, "expert_num", 2);
    AttrUtils::SetInt(op_desc, "expert_token_num_type", 0);
    AttrUtils::SetBool(op_desc, "count_flag", true);
    AttrUtils::SetInt(op_desc, "quant_mode", 4);
    AttrUtils::SetListInt(op_desc, "expert_range", {0, 2});
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .OutputNum(3)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV3")(context), GRAPH_SUCCESS);
  }
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV3", "moe_v3_quant_8");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                             "count_flag", "quant_mode", "expert_range"}) {
      op_desc->AppendIrAttrName(name);
    }
    AttrUtils::SetInt(op_desc, "quant_mode", 8);
    AttrUtils::SetInt(op_desc, "active_num", 8);
    AttrUtils::SetInt(op_desc, "expert_capacity", 4);
    AttrUtils::SetInt(op_desc, "expert_num", 2);
    AttrUtils::SetInt(op_desc, "drop_pad_mode", 0);
    AttrUtils::SetInt(op_desc, "expert_token_num_type", 0);
    AttrUtils::SetBool(op_desc, "count_flag", false);
    AttrUtils::SetListInt(op_desc, "expert_range", {0, 2});
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .OutputNum(4)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV3")(context), GRAPH_SUCCESS);
  }
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV3", "moe_v3_bad_quant");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                             "count_flag", "quant_mode", "expert_range"}) {
      op_desc->AppendIrAttrName(name);
    }
    AttrUtils::SetInt(op_desc, "quant_mode", 10);
    AttrUtils::SetInt(op_desc, "active_num", 8);
    AttrUtils::SetInt(op_desc, "expert_capacity", 4);
    AttrUtils::SetInt(op_desc, "expert_num", 2);
    AttrUtils::SetInt(op_desc, "drop_pad_mode", 0);
    AttrUtils::SetInt(op_desc, "expert_token_num_type", 0);
    AttrUtils::SetBool(op_desc, "count_flag", false);
    AttrUtils::SetListInt(op_desc, "expert_range", {0, 2});
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .OutputNum(4)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV3")(context), UNSUPPORTED);
  }
  {
    InferSymbolShapeContextTestBuilder builder("MoeInitRoutingV3", "moe_v3_non_quant_block");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                             "count_flag", "quant_mode", "expert_range"}) {
      op_desc->AppendIrAttrName(name);
    }
    AttrUtils::SetInt(op_desc, "quant_mode", -1);
    AttrUtils::SetInt(op_desc, "active_num", 8);
    AttrUtils::SetInt(op_desc, "expert_capacity", 4);
    AttrUtils::SetInt(op_desc, "expert_num", 2);
    AttrUtils::SetInt(op_desc, "drop_pad_mode", 0);
    AttrUtils::SetInt(op_desc, "expert_token_num_type", 0);
    AttrUtils::SetBool(op_desc, "count_flag", false);
    AttrUtils::SetListInt(op_desc, "expert_range", {0, 2});
    auto context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, k}))
                       .AppendInputSymbolTensor(gert::SymbolShape({n, h, Symbol(2)}))
                       .OutputNum(4)
                       .Build();
    EXPECT_EQ(GetInferFunc("MoeInitRoutingV3")(context), GRAPH_SUCCESS);
  }
}

static void BuildStridedSliceInferContext(InferSymbolShapeContextTestBuilder &builder,
                                          const std::initializer_list<Expression> &x_values,
                                          const std::vector<Expression> &begin_values,
                                          const std::vector<Expression> &end_values,
                                          const std::vector<Expression> &strides_values, int64_t start_mask,
                                          int64_t end_mask, int64_t ellipsis_mask, int64_t new_axis_mask,
                                          int64_t shrink_axis_maks);
static void BuildStridedSliceV3InferContext(InferSymbolShapeContextTestBuilder &builder,
                                            const std::initializer_list<Expression> &x_values,
                                            const std::vector<Expression> &begin_values,
                                            const std::vector<Expression> &end_values,
                                            const std::vector<Expression> &axes_values,
                                            const std::vector<Expression> &strides_values, bool with_axes = true,
                                            bool with_strides = true);

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceInvalidSpecifications) {
  const auto run_v1 = [](const std::vector<Expression> &begin, const std::vector<Expression> &end,
                         const std::vector<Expression> &stride, graphStatus expected) {
    auto func = GetInferFunc("StridedSlice");
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_invalid_spec");
    BuildStridedSliceInferContext(builder, {Symbol(4), Symbol(5)}, begin, end, stride, 0, 0, 0, 0, 0);
    auto context = builder.Build();
    EXPECT_EQ(func(context), expected);
  };
  run_v1({Symbol(0)}, {Symbol(4), Symbol(5)}, {Symbol(1)}, PARAM_INVALID);
  run_v1({Symbol(0)}, {Symbol(4)}, {Symbol("dynamic_stride")}, UNSUPPORTED);
  run_v1({Symbol(0)}, {Symbol(4)}, {Symbol(0)}, PARAM_INVALID);

  const auto run_v2 = [](const std::vector<Expression> &begin, const std::vector<Expression> &end,
                         const std::vector<Expression> &axes, const std::vector<Expression> &strides,
                         graphStatus expected) {
    auto func = GetInferFunc("StridedSliceV2");
    InferSymbolShapeContextTestBuilder builder("StridedSliceV2", "stridedslice_v2_invalid_spec");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto &name : {"start_mask", "end_mask", "ellipsis_mask", "new_axis_mask", "shrink_axis_mask"}) {
      op_desc->AppendIrAttrName(name);
      AttrUtils::SetInt(op_desc, name, 0);
    }
    op_desc->AppendIrInput("x", kIrInputRequired);
    op_desc->AppendIrInput("begin", kIrInputRequired);
    op_desc->AppendIrInput("end", kIrInputRequired);
    op_desc->AppendIrInput("axes", kIrInputOptional);
    op_desc->AppendIrInput("strides", kIrInputOptional);
    op_desc->AddInputDesc("x", GeTensorDesc());
    op_desc->AddInputDesc("begin", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
    op_desc->AddInputDesc("end", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
    op_desc->AddInputDesc("axes", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
    op_desc->AddInputDesc("strides", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
    builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(4), Symbol(5)}))
        .AppendInputSymbolTensor(gert::SymbolShape({Symbol(begin.size())}), true, &begin)
        .AppendInputSymbolTensor(gert::SymbolShape({Symbol(end.size())}), true, &end)
        .AppendInputSymbolTensor(gert::SymbolShape({Symbol(axes.size())}), true, &axes)
        .AppendInputSymbolTensor(gert::SymbolShape({Symbol(strides.size())}), true, &strides)
        .OutputNum(1);
    auto context = builder.Build();
    EXPECT_EQ(func(context), expected);
  };
  run_v2({Symbol(0)}, {Symbol(4)}, {}, {Symbol(1)}, GRAPH_SUCCESS);
  run_v2({Symbol(0)}, {Symbol(4)}, {Symbol(0)}, {Symbol(1), Symbol(1)}, PARAM_INVALID);
  run_v2({Symbol(0)}, {Symbol(4), Symbol(5)}, {Symbol(0)}, {Symbol(1)}, PARAM_INVALID);
  run_v2({Symbol(0)}, {Symbol(4)}, {Symbol(3)}, {Symbol(1)}, PARAM_INVALID);
  run_v2({Symbol(0), Symbol(0)}, {Symbol(4), Symbol(5)}, {Symbol(0), Symbol(0)}, {Symbol(1), Symbol(1)}, PARAM_INVALID);

  const auto run_v3 = [](const std::vector<Expression> &begin, const std::vector<Expression> &end,
                         const std::vector<Expression> &axes, const std::vector<Expression> &strides,
                         graphStatus expected) {
    auto func = GetInferFunc("StridedSliceV3");
    InferSymbolShapeContextTestBuilder builder("StridedSliceV3", "stridedslice_v3_invalid_spec");
    BuildStridedSliceV3InferContext(builder, {Symbol(4), Symbol(5)}, begin, end, axes, strides);
    auto context = builder.Build();
    EXPECT_EQ(func(context), expected);
  };
  run_v3({Symbol(4)}, {Symbol(0)}, {Symbol(0)}, {Symbol(1)}, GRAPH_SUCCESS);
  run_v3({Symbol(0)}, {Symbol(4)}, {Symbol(2)}, {Symbol(1)}, PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceMissingEndDoesNotAddGuard) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_missing_end");
  BuildStridedSliceInferContext(builder, {s0, s1}, {Symbol(0)}, {Symbol(4)}, {Symbol(1)}, 0, 0, 0, 0, 0);

  auto context = builder.Build();
  ASSERT_EQ(GetInferFunc("StridedSlice")(context), SUCCESS);
  const auto output_shape = context->GetOutputSymbolShape(0);
  ASSERT_NE(output_shape, nullptr);
  ASSERT_EQ(output_shape->GetDimNum(), 2);
  EXPECT_EQ(output_shape->GetDim(1), s1);
  for (const auto &guard_info : shape_env.GetAllSymbolCheckInfos()) {
    EXPECT_EQ(std::string(guard_info.expr.Str().get()).find("s1"), std::string::npos);
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForCast) {
  TestForElementWise("cast", "Cast");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEqual) {
  TestForBroadCast("equal", "Equal");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGreater) {
  TestForBroadCast("greater", "Greater");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForNotEqual) {
  TestForBroadCast("notequal", "NotEqual");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMaximum) {
  TestForBroadCast("maximum", "Maximum");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMinimum) {
  TestForBroadCast("minimum", "Minimum");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLogicalAnd) {
  TestForBroadCast("logicaland", "LogicalAnd");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLogicalOr) {
  TestForBroadCast("logicalor", "LogicalOr");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForDiv) {
  TestForBroadCast("div", "Div");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLessEqual) {
  TestForBroadCast("lessequal", "LessEqual");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGreaterEqual) {
  TestForBroadCast("greaterEqual", "GreaterEqual");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForDivNoNan) {
  TestForBroadCast("divNoNan", "DivNoNan");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLeakyReluGrad) {
  TestForBroadCast("leakyReluGrad", "LeakyReluGrad");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReluGrad) {
  TestForBroadCast("relugrad", "ReluGrad");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBitwiseAnd) {
  TestForBroadCast("bitewiseand", "BitwiseAnd");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFloorDiv) {
  TestForBroadCast("floorDiv", "FloorDiv");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFloorMod) {
  TestForBroadCast("floorMod", "FloorMod");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSqrt) {
  TestForElementWise("sqrt", "Sqrt");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftplus) {
  TestForElementWise("softplus", "Softplus");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEluGrad) {
  TestForBroadCast("eluGrad", "EluGrad");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftmaxGrad) {
  TestForBroadCast("softmaxGrad", "SoftmaxGrad");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTanhGrad) {
  TestForBroadCast("tanhGrad", "TanhGrad");
}

static void TestForReduce(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  auto kZero = ge::Symbol(0);
  auto kOne = ge::Symbol(1);
  auto kTwo = ge::Symbol(2);
  auto kNegOne = ge::Symbol(-1);
  auto kBig = ge::Symbol(999);

  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);

  // Test cases
  // keep_dims=true {s0, s0} axes={0} -> {1, s0}
  std::vector<ge::Expression> symbol_axes = {kZero};
  RUN_REDUCE_TEST(gert::SymbolShape({s0, s0}), &symbol_axes, true, gert::SymbolShape({kOne, s0}), ge::GRAPH_SUCCESS);

  // keep_dims=true {s3, s2, s1, s0} axes={1,2} -> {s3, 1, 1, s0}
  symbol_axes = {kOne, kTwo};
  RUN_REDUCE_TEST(gert::SymbolShape({s3, s2, s1, s0}), &symbol_axes, true, gert::SymbolShape({s3, kOne, kOne, s0}),
                  ge::GRAPH_SUCCESS);

  // keep_dims=true {10, 7, 9} axes={-1} -> {10, 7, 1}
  symbol_axes = {kNegOne};
  RUN_REDUCE_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), &symbol_axes, true,
                  gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(1)}), ge::GRAPH_SUCCESS);

  // keep_dims=false {s3, s2, s1, s0} axes={1,2} -> {s3, s0}
  symbol_axes = {kOne, kTwo};
  RUN_REDUCE_TEST(gert::SymbolShape({s3, s2, s1, s0}), &symbol_axes, false, gert::SymbolShape({s3, s0}),
                  ge::GRAPH_SUCCESS);

  // keep_dims=false {10, 7, 9} axes={1} -> {10, 9}
  symbol_axes = {kOne};
  RUN_REDUCE_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), &symbol_axes, false,
                  gert::SymbolShape({ge::Symbol(10), ge::Symbol(9)}), ge::GRAPH_SUCCESS);

  // keep_dims=false {10, 7, 9} axes={-1} -> {10, 7}
  symbol_axes = {kNegOne};
  RUN_REDUCE_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), &symbol_axes, false,
                  gert::SymbolShape({ge::Symbol(10), ge::Symbol(7)}), ge::GRAPH_SUCCESS);

  // keep_dims=false  {10, 7, 9} axes={} -> {10, 7, 9}
  symbol_axes = {};
  RUN_REDUCE_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), &symbol_axes, false,
                  gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), ge::GRAPH_SUCCESS);

  // axes is symbol, check return UNSUPPORTED
  symbol_axes = {s2};
  RUN_REDUCE_TEST(gert::SymbolShape({s3, s2, s1, s0}), &symbol_axes, true, gert::SymbolShape({s3, kOne, kOne, s0}),
                  UNSUPPORTED);

  // axes not in dim num, check return PARAM_INVALID
  symbol_axes = {kBig};
  RUN_REDUCE_TEST(gert::SymbolShape({s3, s2, s1, s0}), &symbol_axes, true, gert::SymbolShape({s3, kOne, kOne, s0}),
                  PARAM_INVALID);

  // keep_dims=false  {10, 7, 9} axes=nullptr -check return UNSUPPORTED
  RUN_REDUCE_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), nullptr, false,
                  gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceSum) {
  TestForReduce("reduceSum", "ReduceSum");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceMax) {
  TestForReduce("reduceMax", "ReduceMax");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceMin) {
  TestForReduce("reduceMin", "ReduceMin");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceProd) {
  TestForReduce("reduceProd", "ReduceProd");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceMean) {
  TestForReduce("reduceMean", "ReduceMean");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceAll) {
  TestForReduce("reduceAll", "ReduceAll");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceAny) {
  TestForReduce("reduceAny", "ReduceAny");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForNeg) {
  TestForElementWise("neg", "Neg");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForNPow) {
  TestForBroadCast("pow", "Pow");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLogicalNot) {
  TestForElementWise("logicalnot", "LogicalNot");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIdentity) {
  TestForElementWise("Identity", "Identity");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSoftmaxV2) {
  TestForElementWise("SoftmaxV2", "SoftmaxV2");
}

/**
 * 测试场景：LogSoftmaxV2 单输入、单输出的符号 Shape 透传推导。
 * 测试输入：logits 的符号 Shape 为 [s0,s1,s2]，axes 使用默认值 [-1]。
 * 期望输出：logsoftmax 的符号 Shape 与 logits 一致，为 [s0,s1,s2]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLogSoftmaxV2) {
  TestForElementWise("LogSoftmaxV2", "LogSoftmaxV2");
}

/**
 * 测试场景：MatrixDiag 根据输入 Shape 构造批量矩阵的符号 Shape。
 * 测试输入：x 的符号 Shape 为 [B,M,N]。
 * 期望输出：y 的符号 Shape 为 [B,M,N,N]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiag) {
  const auto func = GetInferFunc("MatrixDiag");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto m = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto n = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("MatrixDiag", "matrix_diag");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, m, n})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, m, n, n}));
}

/**
 * 测试场景：MaxPoolWithArgmax 对 NHWC 输入执行 VALID 池化的双输出符号 Shape 推导。
 * 测试输入：x=[N,H,W,C]，ksize=[1,2,2,1]，strides=[1,2,2,1]，padding=VALID。
 * 期望输出：y 和 argmax 均为 [N,floor((H-1)/2),floor((W-1)/2),C]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMaxPoolWithArgmax) {
  const auto func = GetInferFunc("MaxPoolWithArgmax");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto w = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 2));
  const auto c = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("MaxPoolWithArgmax", "max_pool_with_argmax");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("ksize");
  op_desc->AppendIrAttrName("strides");
  op_desc->AppendIrAttrName("padding");
  op_desc->AppendIrAttrName("Targmax");
  op_desc->AppendIrAttrName("include_batch_in_index");
  op_desc->AppendIrAttrName("data_format");
  op_desc->AppendIrAttrName("nan_prop");
  ge::AttrUtils::SetListInt(op_desc, "ksize", {1, 2, 2, 1});
  ge::AttrUtils::SetListInt(op_desc, "strides", {1, 2, 2, 1});
  ge::AttrUtils::SetStr(op_desc, "padding", "VALID");
  ge::AttrUtils::SetInt(op_desc, "Targmax", 9);
  ge::AttrUtils::SetBool(op_desc, "include_batch_in_index", false);
  ge::AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  ge::AttrUtils::SetBool(op_desc, "nan_prop", false);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h, w, c})).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expected = gert::SymbolShape(
      {n, sym::Floor((h - Symbol(2) + Symbol(2)) / Symbol(2)), sym::Floor((w - Symbol(2) + Symbol(2)) / Symbol(2)), c});
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), expected);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), expected);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForApplyGradientDescent) {
  TestForElementWise("ApplyGradientDescent", "ApplyGradientDescent");
}

/**
 * 测试场景：Addcmul 三个参与广播的输入计算单输出符号 Shape。
 * 测试输入：input_data=[B,S,H]、x1=[1,S,H]、x2=[H]，value 为不参与 Shape 推导的单元素输入。
 * 期望输出：y 的符号 Shape 为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAddcmul) {
  const auto func = GetInferFunc("Addcmul");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto input_data_shape = gert::SymbolShape({b, s, h});
  const auto x1_shape = gert::SymbolShape({Symbol(1), s, h});
  const auto x2_shape = gert::SymbolShape({h});
  const auto value_shape = gert::SymbolShape({Symbol(1)});

  InferSymbolShapeContextTestBuilder builder("Addcmul", "addcmul");
  auto infer_context = builder.AppendInputSymbolTensor(input_data_shape)
                           .AppendInputSymbolTensor(x1_shape)
                           .AppendInputSymbolTensor(x2_shape)
                           .AppendInputSymbolTensor(value_shape)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), input_data_shape);
}

/**
 * 测试场景：AdjacentDifference 单输入、单输出的符号 Shape 推导。
 * 测试输入：输入 x 的符号 Shape 为 [s0, s1]。
 * 期望输出：输出 y 的符号 Shape 与 x 一致，为 [s0, s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAdjacentDifference) {
  TestForElementWise("AdjacentDifference", "AdjacentDifference");
}

/**
 * 测试场景：ArgMaxV2 按常量 dimension 删除输入 Shape 的指定维度。
 * 测试输入：x 的符号 Shape 为 [B,S,H]，dimension 为单值常量 -1。
 * 期望输出：y 的符号 Shape 为 [B,S]，并保留未归约维度的 Expression。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForArgMaxV2) {
  const auto func = GetInferFunc("ArgMaxV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto x_shape = gert::SymbolShape({b, s, h});
  const std::vector<Expression> dimension_value = {Symbol(-1)};

  InferSymbolShapeContextTestBuilder builder("ArgMaxV2", "arg_max_v2");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc("x", GeTensorDesc());
  op_desc->AddInputDesc("dimension", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  op_desc->AppendIrAttrName("dtype");
  ge::AttrUtils::SetInt(op_desc, "dtype", DT_INT64);
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({}), true, &dimension_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s}));
}

/**
 * 测试场景：AsStrided 根据 size 数据依赖推导输出符号 Shape。
 * 测试输入：size 的常量值为 [2,3,4]，stride 和 storage_offset 作为数据依赖输入存在。
 * 期望输出：y 的符号 Shape 为 [2,3,4]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAsStrided) {
  const auto func = GetInferFunc("AsStrided");
  ASSERT_NE(func, nullptr);
  const std::vector<Expression> size_value = {Symbol(2), Symbol(3), Symbol(4)};
  const std::vector<Expression> stride_value = {Symbol(12), Symbol(4), Symbol(1)};
  const std::vector<Expression> offset_value = {Symbol(0)};
  InferSymbolShapeContextTestBuilder builder("AsStrided", "as_strided");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), Symbol(3), Symbol(4)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(3)}), true, &size_value)
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(3)}), true, &stride_value)
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &offset_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(2), Symbol(3), Symbol(4)}));
}

/**
 * 测试场景：Atan2 两输入广播后的单输出符号 Shape 推导。
 * 测试输入：x1 的符号 Shape 为 [B,S,H]，x2 的符号 Shape 为 [1,S,H]。
 * 期望输出：y 的符号 Shape 为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAtan2) {
  const auto func = GetInferFunc("Atan2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto x1_shape = gert::SymbolShape({b, s, h});
  const auto x2_shape = gert::SymbolShape({Symbol(1), s, h});

  InferSymbolShapeContextTestBuilder builder("Atan2", "atan2");
  auto infer_context = builder.AppendInputSymbolTensor(x1_shape).AppendInputSymbolTensor(x2_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), x1_shape);
}

/**
 * 测试场景：Lerp 三输入广播后的单输出符号 Shape 推导。
 * 测试输入：start=[B,S,H]、end=[1,S,H]、weight=[H]。
 * 期望输出：y 的符号 Shape 为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLerp) {
  const auto func = GetInferFunc("Lerp");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto start_shape = gert::SymbolShape({b, s, h});
  const auto end_shape = gert::SymbolShape({Symbol(1), s, h});
  const auto weight_shape = gert::SymbolShape({h});
  InferSymbolShapeContextTestBuilder builder("Lerp", "lerp");
  auto infer_context = builder.AppendInputSymbolTensor(start_shape)
                           .AppendInputSymbolTensor(end_shape)
                           .AppendInputSymbolTensor(weight_shape)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), start_shape);
}

/**
 * 测试场景：PRelu 两输入广播后的单输出符号 Shape 推导。
 * 测试输入：x 的符号 Shape 为 [N,C,H,W]，weight 的符号 Shape 为 [1,C,1,1]。
 * 期望输出：y 的符号 Shape 为 [N,C,H,W]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForPRelu) {
  const auto func = GetInferFunc("PRelu");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto c = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  const auto w = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 3));
  const auto x_shape = gert::SymbolShape({n, c, h, w});
  const auto weight_shape = gert::SymbolShape({Symbol(1), c, Symbol(1), Symbol(1)});
  InferSymbolShapeContextTestBuilder builder("PRelu", "prelu");
  auto infer_context =
      builder.AppendInputSymbolTensor(x_shape).AppendInputSymbolTensor(weight_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
}

/**
 * 测试场景：RepeatInterleave 沿 axis 维重复元素后的符号 Shape 推导。
 * 测试输入：x 的符号 Shape 为 [B,S]，repeats 为单元素常量 [2]，axis=1。
 * 期望输出：y 的符号 Shape 为 [B,S*2]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRepeatInterleave) {
  const auto func = GetInferFunc("RepeatInterleave");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto input_shape = gert::SymbolShape({b, s});
  const auto repeats_shape = gert::SymbolShape({Symbol(1)});
  const std::vector<Expression> repeats = {Symbol(2)};
  InferSymbolShapeContextTestBuilder builder("RepeatInterleave", "repeat_interleave");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  ge::AttrUtils::SetInt(op_desc, "axis", 1);
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(repeats_shape, true, &repeats)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s * Symbol(2)}));
}

/**
 * 测试场景：AvgPool 根据 VALID 池化属性推导符号 Shape。
 * 测试输入：x 的符号 Shape 为 [N,H,W,C]，ksize=[1,2,2,1]，strides=[1,2,2,1]，padding=VALID。
 * 期望输出：y 的符号 Shape 为 [N,floor((H-1)/2),floor((W-1)/2),C]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAvgPool) {
  const auto func = GetInferFunc("AvgPool");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto w = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 2));
  const auto c = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("AvgPool", "avg_pool");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("ksize");
  op_desc->AppendIrAttrName("strides");
  op_desc->AppendIrAttrName("padding");
  op_desc->AppendIrAttrName("data_format");
  ge::AttrUtils::SetListInt(op_desc, "ksize", {1, 2, 2, 1});
  ge::AttrUtils::SetListInt(op_desc, "strides", {1, 2, 2, 1});
  ge::AttrUtils::SetStr(op_desc, "padding", "VALID");
  ge::AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h, w, c})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(
      SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
      SymbolicInferUtil::GetSymbolDims(gert::SymbolShape({n, sym::Floor((h - Symbol(2) + Symbol(2)) / Symbol(2)),
                                                          sym::Floor((w - Symbol(2) + Symbol(2)) / Symbol(2)), c})));
}

/**
 * 测试场景：MaxPool 根据 VALID 池化属性推导符号 Shape。
 * 测试输入：x 的符号 Shape 为 [N,H,W,C]，ksize=[1,2,2,1]，strides=[1,2,2,1]，padding=VALID。
 * 期望输出：y 的符号 Shape 为 [N,floor((H-1)/2),floor((W-1)/2),C]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMaxPool) {
  const auto func = GetInferFunc("MaxPool");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto w = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 2));
  const auto c = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("MaxPool", "max_pool");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("ksize");
  op_desc->AppendIrAttrName("strides");
  op_desc->AppendIrAttrName("padding");
  op_desc->AppendIrAttrName("data_format");
  ge::AttrUtils::SetListInt(op_desc, "ksize", {1, 2, 2, 1});
  ge::AttrUtils::SetListInt(op_desc, "strides", {1, 2, 2, 1});
  ge::AttrUtils::SetStr(op_desc, "padding", "VALID");
  ge::AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h, w, c})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(
      SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
      SymbolicInferUtil::GetSymbolDims(gert::SymbolShape({n, sym::Floor((h - Symbol(2) + Symbol(2)) / Symbol(2)),
                                                          sym::Floor((w - Symbol(2) + Symbol(2)) / Symbol(2)), c})));
}

/**
 * 测试场景：IndexPutV2 单输出符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [B,S,H]，value、indexed_sizes、indexed_strides 和动态 indices 仅描述写回位置。
 * 期望输出：输出 x 的符号 Shape 与输入 x 一致，为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIndexPutV2) {
  const auto func = GetInferFunc("IndexPutV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const std::vector<Expression> indices_value = {Symbol(0)};
  InferSymbolShapeContextTestBuilder builder("IndexPutV2", "index_put_v2");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddDynamicInputDesc("indices", 1, true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &indices_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s, h}));
}

/**
 * 测试场景：Cumsum 单输出的符号 Shape 透传推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1,s2]，axis 为标量数据依赖输入，exclusive 和 reverse 使用默认值。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0,s1,s2]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForCumsum) {
  TestForElementWise("Cumsum", "Cumsum");
}

/**
 * 测试场景：IsInf 单输入、单输出的符号 Shape 透传推导。
 * 测试输入：输入 x 的符号 Shape 为 [s0,s1]。
 * 期望输出：输出 y 的符号 Shape 与 x 一致，为 [s0,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIsInf) {
  TestForElementWise("IsInf", "IsInf");
}

/**
 * 测试场景：Expm1 单输入、单输出的符号 Shape 透传推导。
 * 测试输入：输入 x 的符号 Shape 为 [s0, s1, s2]。
 * 期望输出：输出 y 的符号 Shape 与 x 一致，为 [s0, s1, s2]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForExpm1) {
  TestForElementWise("Expm1", "Expm1");
}

/**
 * 测试场景：Eye 根据矩阵行列和 batch_shape 属性推导输出符号 Shape。
 * 测试输入：num_rows=3、num_columns=4、batch_shape=[2]。
 * 期望输出：y 的符号 Shape 为 [2,3,4]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEye) {
  const auto func = GetInferFunc("Eye");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("Eye", "eye");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_rows");
  op_desc->AppendIrAttrName("num_columns");
  op_desc->AppendIrAttrName("batch_shape");
  op_desc->AppendIrAttrName("dtype");
  ge::AttrUtils::SetInt(op_desc, "num_rows", 3);
  ge::AttrUtils::SetInt(op_desc, "num_columns", 4);
  ge::AttrUtils::SetListInt(op_desc, "batch_shape", {2});
  ge::AttrUtils::SetInt(op_desc, "dtype", 0);
  auto infer_context = builder.OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(2), Symbol(3), Symbol(4)}));
}

/**
 * 测试场景：ForeachNorm 动态输入/动态输出列表的符号 Shape 推导。
 * 测试输入：两个动态 x 输入的符号 Shape 分别为 [B,S] 和 [H]，scalar 为不参与 Shape 推导的标量输入。
 * 期望输出：两个动态 y 输出的符号 Shape 均为 [1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForForeachNorm) {
  const auto func = GetInferFunc("ForeachNorm");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("ForeachNorm", "foreach_norm");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddDynamicInputDesc("x", 2, true);
  op_desc->AddInputDesc("scalar", GeTensorDesc(GeShape(), FORMAT_ND, DT_FLOAT));
  op_desc->AddDynamicOutputDesc("y", 2, true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s}))
                           .AppendInputSymbolTensor(gert::SymbolShape({h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({}))
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(1)}));
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({Symbol(1)}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAssignAdd) {
  TestForElementWise("AssignAdd", "AssignAdd");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSplit) {
  auto func = GetInferFunc("Split");
  ASSERT_TRUE(func != nullptr);

  // input_shape是null
  InferSymbolShapeContextTestBuilder builder("Split", "split");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  // 不存在attr
  builder.Destroy();

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));

  std::vector<ge::Expression> symbol_value = {Symbol(1)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // num_split不是正数
  builder.Destroy();
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", -1);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // split_num不合法
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  symbol_value = {Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // split_dim nullptr
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), false, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  // split_dim value为空
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  symbol_value = {};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  // split_dim value为空
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  symbol_value = {s0};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  // 正常split_dim = 1
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  symbol_value = {Symbol(1)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto output_shape0 = infer_context->GetOutputSymbolShape(0);
  auto output_shape1 = infer_context->GetOutputSymbolShape(1);
  auto in_shape = infer_context->GetInputSymbolShape(1);
  ASSERT_EQ(in_shape->GetDimNum(), output_shape0->GetDimNum());
  ASSERT_EQ(in_shape->GetDimNum(), output_shape1->GetDimNum());

  // dim 1
  ASSERT_EQ(in_shape->GetDim(0), output_shape0->GetDim(0));
  ASSERT_EQ(in_shape->GetDim(0), output_shape1->GetDim(0));
  // dim 2
  auto dim2_expect = in_shape->GetDim(1) / ge::Symbol(2);
  ASSERT_EQ(dim2_expect, output_shape0->GetDim(1));
  ASSERT_EQ(dim2_expect, output_shape1->GetDim(1));

  // 正常split_dim = -1
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  symbol_value = {Symbol(-2)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  output_shape0 = infer_context->GetOutputSymbolShape(0);
  output_shape1 = infer_context->GetOutputSymbolShape(1);
  in_shape = infer_context->GetInputSymbolShape(1);
  ASSERT_EQ(in_shape->GetDimNum(), output_shape0->GetDimNum());
  ASSERT_EQ(in_shape->GetDimNum(), output_shape1->GetDimNum());

  // dim 1
  auto dim1_expect = in_shape->GetDim(0) / ge::Symbol(2);
  ASSERT_EQ(dim1_expect, output_shape0->GetDim(0));
  ASSERT_EQ(dim1_expect, output_shape1->GetDim(0));
  // dim 2
  ASSERT_EQ(in_shape->GetDim(1), output_shape0->GetDim(1));
  ASSERT_EQ(in_shape->GetDim(1), output_shape1->GetDim(1));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSplitV) {
  // input0: data
  // input1: size_splits
  // input2: split_dim
  // attr0: num_split
  auto func = GetInferFunc("SplitV");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("SplitV", "splitv");
  {
    // 1. num_split校验失败
    auto op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", -1);
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));

    std::vector<ge::Expression> size_splits_symbol_value = {Symbol(1), Symbol(-1), Symbol(2)};
    std::vector<ge::Expression> split_dim_symbol_value = {Symbol(0)};

    auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                             .AppendInputSymbolTensor(gert::SymbolShape(), true, &size_splits_symbol_value)
                             .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim_symbol_value)
                             .OutputNum(3)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

    // test no symbol value case 1
    builder.Destroy();
    op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", 2);
    infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, nullptr)
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, nullptr)
                        .OutputNum(3)
                        .Build();
    ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

    // test no symbol value case 2
    builder.Destroy();
    op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", 2);
    infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, nullptr)
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim_symbol_value)
                        .OutputNum(3)
                        .Build();
    ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

    // test no symbol value case 3
    builder.Destroy();
    op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", 3);
    size_splits_symbol_value = {s0, Symbol(-1), Symbol(2)};
    split_dim_symbol_value = {Symbol(1)};
    infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, &size_splits_symbol_value)
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim_symbol_value)
                        .OutputNum(3)
                        .Build();
    ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

    // 2. split_dim 校验失败
    builder.Destroy();
    op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", 3);
    size_splits_symbol_value = {Symbol(1), Symbol(-1), Symbol(2)};
    split_dim_symbol_value = {Symbol(3)};
    infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, &size_splits_symbol_value)
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim_symbol_value)
                        .OutputNum(3)
                        .Build();
    ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

    // 3. dynamic_value_num校验失败,有多个-1
    builder.Destroy();
    op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", 3);
    size_splits_symbol_value = {Symbol(1), Symbol(-1), Symbol(-1)};
    split_dim_symbol_value = {Symbol(1)};
    infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, &size_splits_symbol_value)
                        .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim_symbol_value)
                        .OutputNum(3)
                        .Build();
    ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  }
  {
    // 4. 正常情况
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", 3);
    std::vector<ge::Expression> size_splits_symbol_value = {Symbol(1), Symbol(-1), Symbol(2)};
    std::vector<ge::Expression> split_dim_symbol_value = {Symbol(1)};
    auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                             .AppendInputSymbolTensor(gert::SymbolShape(), true, &size_splits_symbol_value)
                             .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim_symbol_value)
                             .OutputNum(3)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    auto output_shape0 = infer_context->GetOutputSymbolShape(0);
    auto output_shape1 = infer_context->GetOutputSymbolShape(1);
    auto output_shape2 = infer_context->GetOutputSymbolShape(2);
    auto in_shape = infer_context->GetInputSymbolShape(0);
    ASSERT_EQ(in_shape->GetDimNum(), output_shape0->GetDimNum());
    ASSERT_EQ(in_shape->GetDimNum(), output_shape1->GetDimNum());
    ASSERT_EQ(in_shape->GetDimNum(), output_shape2->GetDimNum());

    // dim 1
    ASSERT_EQ(in_shape->GetDim(0), output_shape0->GetDim(0));
    ASSERT_EQ(in_shape->GetDim(0), output_shape1->GetDim(0));
    ASSERT_EQ(in_shape->GetDim(0), output_shape2->GetDim(0));
    // dim 2
    ASSERT_EQ(Symbol(1), output_shape0->GetDim(1));
    ASSERT_EQ(in_shape->GetDim(1) - Symbol(3), output_shape1->GetDim(1));
    ASSERT_EQ(Symbol(2), output_shape2->GetDim(1));

    const std::vector<SymbolCheckInfo> assert_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_infos.size(), 1);
    const std::set<std::string> assert_guard = {"ExpectLe(3, s1)"};
    for (auto &iter : assert_infos) {
      EXPECT_NE(assert_guard.find(std::string(iter.expr.Str().get())), assert_guard.end());
    }
  }
  {
    // 5. 异常情况：size_splits之和大于dim
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("num_split");
    AttrUtils::SetInt(op_desc, "num_split", 3);
    std::vector<ge::Expression> size_splits_symbol_value = {Symbol(3), Symbol(-1), Symbol(2)};
    std::vector<ge::Expression> split_dim_symbol_value = {Symbol(1)};
    auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                             .AppendInputSymbolTensor(gert::SymbolShape(), true, &size_splits_symbol_value)
                             .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim_symbol_value)
                             .OutputNum(3)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_PARAM_INVALID);
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSplitVConcreteSizes) {
  auto func = GetInferFunc("SplitV");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("SplitV", "splitv_concrete");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  const std::vector<Expression> size_splits = {Symbol(1), Symbol(3)};
  const std::vector<Expression> split_dim = {Symbol(1)};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), Symbol(4)}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &size_splits)
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &split_dim)
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(2), Symbol(1)}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({Symbol(2), Symbol(3)}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFill) {
  auto func = GetInferFunc("Fill");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("Fill", "fill");

  // 正常场景：入参dims值为[3, 3, 4, 5], 期望fill输出的shape:{3, 3, 4, 5}
  auto s3 = ge::Symbol(3);
  auto s4 = ge::Symbol(4);
  auto s5 = ge::Symbol(5);
  std::vector<ge::Expression> dims = {s3, s3, s4, s5};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &dims).OutputNum(1).Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  auto output_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(*output_shape, gert::SymbolShape({s3, s3, s4, s5}));

  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, nullptr).OutputNum(1).Build();

  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSlice) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  Symbol s0 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 0));
  Symbol s1 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 1));
  auto unknown = Symbol(-1);
  auto unkown2 = Symbol(-2);
  auto k0 = Symbol(0);
  auto k1 = Symbol(1);
  auto k2 = Symbol(2);
  auto k3 = Symbol(3);
  auto k36 = Symbol(36);
  auto k37 = Symbol(37);

  auto op_type = "Slice";
  auto op_name = "slice";
  // 场景1：size没有-1 -> 结果为 size
  vector input_shapes = {gert::SymbolShape({s0, s1})};
  vector data_depends = {gert::SymbolTensor({k2}, {k0, k0}), gert::SymbolTensor({k2}, {k1, k2})};
  vector output_shapes = {gert::SymbolShape({k1, k2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景2：size有-1 -> 结果为 input - offset
  input_shapes = {gert::SymbolShape({s0, s1})};
  data_depends = {gert::SymbolTensor({k2}, {k1, k2}), gert::SymbolTensor({k2}, {k1, unknown})};
  output_shapes = {gert::SymbolShape({k1, s1 - k2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景3：size全是-1 -> 结果为 input - offset
  input_shapes = {gert::SymbolShape({s0, s1})};
  data_depends = {gert::SymbolTensor({k2}, {k1, k2}), gert::SymbolTensor({k2}, {unknown, unknown})};
  output_shapes = {gert::SymbolShape({s0 - k1, s1 - k2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景4：offset有-1 -> 参数无效，不支持
  input_shapes = {gert::SymbolShape({s0, s1})};
  data_depends = {gert::SymbolTensor({k2}, {k1, unknown}), gert::SymbolTensor({k2}, {unknown, unknown})};
  output_shapes = {gert::SymbolShape({s0 - k1, s1 - k2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_PARAM_INVALID);

  // 场景5：size.dim != input.dim -> 参数无效，不支持
  input_shapes = {gert::SymbolShape({s0, s1})};
  data_depends = {gert::SymbolTensor({k2}, {k0, k0}), gert::SymbolTensor({}, {})};
  output_shapes = {gert::SymbolShape({unknown, unknown})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, PARAM_INVALID);

  // 场景6：offset.dim != input.dim-> 参数无效，不支持
  input_shapes = {gert::SymbolShape({s0, s1})};
  data_depends = {gert::SymbolTensor({}, {}), gert::SymbolTensor({k2}, {k36, k37})};
  output_shapes = {gert::SymbolShape({unknown, unknown})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, PARAM_INVALID);

  // test no symbol value case 1
  input_shapes = {gert::SymbolShape({s0, s1})};
  auto tensorx = gert::SymbolTensor();
  data_depends = {gert::SymbolTensor(), gert::SymbolTensor()};
  output_shapes = {gert::SymbolShape({unknown, unknown})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, UNSUPPORTED);

  // test no symbol value case 2
  input_shapes = {gert::SymbolShape({s0, s1})};
  data_depends = {gert::SymbolTensor({k2}, {k36, k37}), gert::SymbolTensor()};
  output_shapes = {gert::SymbolShape({unknown, unknown})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRange) {
  using namespace gert;
  auto op_type = "Range";
  auto op_name = "range";
  vector<SymbolShape> input_shapes;
  vector<SymbolTensor> data_depends;
  vector<SymbolShape> output_shapes;
  auto k1 = Symbol(1);
  // 场景1：都非空，范围整数，步长整数，start < end -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(1)}),   // start
                  SymbolTensor({k1}, {Symbol(10)}),  // end
                  SymbolTensor({k1}, {Symbol(1)})};  // 步长
  output_shapes = {SymbolShape({Symbol(9)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景2：都非空，范围整数，步长小数，start < end -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(1)}),     // start
                  SymbolTensor({k1}, {Symbol(2)}),     // end
                  SymbolTensor({k1}, {Symbol(0.4)})};  // 步长
  output_shapes = {SymbolShape({Symbol(3)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景3：都非空，范围整数，步长小数，start = end -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(1)}),     // start
                  SymbolTensor({k1}, {Symbol(1)}),     // end
                  SymbolTensor({k1}, {Symbol(0.4)})};  // 步长
  output_shapes = {SymbolShape({Symbol(0)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景4：都非空，范围整数，步长小数，start > end，且步长为正数 -> 异常
  data_depends = {SymbolTensor({}, {Symbol(1)}),     // start
                  SymbolTensor({}, {Symbol(0)}),     // end
                  SymbolTensor({}, {Symbol(0.4)})};  // 步长
  output_shapes = {SymbolShape({Symbol(0)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_PARAM_INVALID);
  // 场景5：都非空，范围整数，步长整数，start < end，且start为负数 -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(-1)}),  // start
                  SymbolTensor({k1}, {Symbol(10)}),  // end
                  SymbolTensor({k1}, {Symbol(1)})};  // 步长
  output_shapes = {SymbolShape({Symbol(11)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景6：都非空，范围整数，步长小数，start < end，且start为负数 -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(-1)}),    // start
                  SymbolTensor({k1}, {Symbol(10)}),    // end
                  SymbolTensor({k1}, {Symbol(0.4)})};  // 步长
  output_shapes = {SymbolShape({Symbol(28)})};

  // 场景7：都非空，范围整数，步长整数，start < end，且都为负数 -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(-10)}),  // start
                  SymbolTensor({k1}, {Symbol(-2)}),   // end
                  SymbolTensor({k1}, {Symbol(2)})};   // 步长
  output_shapes = {SymbolShape({Symbol(4)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景8：都非空，范围整数，步长小数，start < end，且都为负数 -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(-10)}),   // start
                  SymbolTensor({k1}, {Symbol(-2)}),    // end
                  SymbolTensor({k1}, {Symbol(0.7)})};  // 步长
  output_shapes = {SymbolShape({Symbol(12)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景9：都非空，范围小数，步长整数，start < end，且都为负数 -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(-10.7)}),  // start
                  SymbolTensor({k1}, {Symbol(-2.8)}),   // end
                  SymbolTensor({k1}, {Symbol(2)})};     // 步长
  output_shapes = {SymbolShape({Symbol(4)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景10：都非空，范围小数，步长小数，start < end，且都为负数 -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(-10.7)}),  // start
                  SymbolTensor({k1}, {Symbol(-2.8)}),   // end
                  SymbolTensor({k1}, {Symbol(0.3)})};   // 步长
  output_shapes = {SymbolShape({Symbol(27)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景11：步长为空(默认值为1) -> 正常
  data_depends = {SymbolTensor({k1}, {Symbol(1)}),  // start
                  SymbolTensor({k1}, {Symbol(3)}),  // end
                  SymbolTensor()};                  // 步长
  output_shapes = {SymbolShape({Symbol(2)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 场景12：end为空(默认值为start) -> 异常
  data_depends = {SymbolTensor({k1}, {Symbol(1)}),   // start
                  SymbolTensor(),                    // end
                  SymbolTensor({k1}, {Symbol(3)})};  // 步长
  output_shapes = {SymbolShape({Symbol(0)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, UNSUPPORTED);

  // 场景13：start为空(默认值为0) -> 异常
  data_depends = {SymbolTensor(),                      // start
                  SymbolTensor({k1}, {Symbol(1)}),     // end
                  SymbolTensor({k1}, {Symbol(0.3)})};  // 步长
  output_shapes = {SymbolShape({Symbol(4)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, UNSUPPORTED);

  // 场景14：都为空 -> 异常
  data_depends = {SymbolTensor(),   // start
                  SymbolTensor(),   // end
                  SymbolTensor()};  // 步长
  output_shapes = {SymbolShape({Symbol(0)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, UNSUPPORTED);

  {
    // 场景15：都非空，范围符号，步长整数，start < end -> 正常
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    data_depends = {SymbolTensor({k1}, {s0}),          // start
                    SymbolTensor({k1}, {s1}),          // end
                    SymbolTensor({k1}, {Symbol(1)})};  // 步长
    output_shapes = {SymbolShape({sym::Ceiling(s1 - s0)})};
    EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 0);
    const std::vector<SymbolCheckInfo> assert_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_infos.size(), 1);
    const std::set<std::string> expect_assert = {"ExpectLe(s0, s1)"};
    for (auto &iter : assert_infos) {
      EXPECT_NE(expect_assert.find(std::string(iter.expr.Str().get())), expect_assert.end());
    }
  }

  // 场景16：都非空，范围整数，步长为0 -> 异常
  data_depends = {SymbolTensor({k1}, {Symbol(1)}),   // start
                  SymbolTensor({k1}, {Symbol(3)}),   // end
                  SymbolTensor({k1}, {Symbol(0)})};  // 步长
  output_shapes = {SymbolShape()};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_PARAM_INVALID);

  // 场景17：缺少输入 -> 异常
  data_depends = {SymbolTensor({k1}, {Symbol(1)}),   // start
                  SymbolTensor({k1}, {Symbol(3)})};  // end
  output_shapes = {SymbolShape({Symbol(2)})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  {
    // 场景18：有且仅有第一个输入 -> 正常
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
    data_depends = {SymbolTensor({}, {s0}), SymbolTensor(), SymbolTensor()};
    output_shapes = {SymbolShape({sym::Ceiling(s0)})};
    EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 0);
    const std::vector<SymbolCheckInfo> assert_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_infos.size(), 1);
    const std::set<std::string> expect_assert = {"ExpectLe(0, s0)"};
    for (auto &iter : assert_infos) {
      EXPECT_NE(expect_assert.find(std::string(iter.expr.Str().get())), expect_assert.end()) << iter.expr.Str().get();
    }
  }
  {
    // 场景19：start>end, delta为负数  -> 异常
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(-1, MakeShared<InputShapeSource>(0, 2));
    data_depends = {SymbolTensor({}, {s0}), SymbolTensor({}, {s1}), SymbolTensor({}, {s2})};
    output_shapes = {SymbolShape({sym::Ceiling((s1 - s0) / s2)})};
    EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 0);
    const std::vector<SymbolCheckInfo> assert_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_infos.size(), 2);
    const std::set<std::string> assert_guard = {"ExpectNe(0, s2)", "ExpectLe((s0 * s2), (s1 * s2))"};
    for (auto &iter : assert_infos) {
      EXPECT_NE(assert_guard.find(std::string(iter.expr.Str().get())), assert_guard.end()) << iter.expr.Str().get();
    }
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConcatV2D) {
  ConcatV2DTest("ConcatV2D");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConcatD) {
  ConcatV2DTest("ConcatD");
}

static void TestForReduceD(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 3));

  auto kOne = ge::Symbol(1);

  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);

  // Test cases
  // keep_dims=true {s0, s1, s2} axes={0, 1} -> {1, 1, s2}
  RUN_REDUCE_D_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({0, 1}), true,
                    gert::SymbolShape({kOne, kOne, s2}), GRAPH_SUCCESS);

  // keep_dims=true {10, 7, 9} axes={-1} -> {10, 7, 1}
  RUN_REDUCE_D_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), std::vector<int64_t>({-1}), true,
                    gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(1)}), ge::GRAPH_SUCCESS);

  // keep_dims=false {s3, s2, s1, s0} axes={1,2} -> {s3, s0}
  RUN_REDUCE_D_TEST(gert::SymbolShape({s3, s2, s1, s0}), std::vector<int64_t>({1, 2}), false,
                    gert::SymbolShape({s3, s0}), ge::GRAPH_SUCCESS);

  // keep_dims=false {10, 7, 9} axes={1} -> {10, 9}
  RUN_REDUCE_D_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), std::vector<int64_t>({1}), false,
                    gert::SymbolShape({ge::Symbol(10), ge::Symbol(9)}), ge::GRAPH_SUCCESS);

  // keep_dims=false {10, 7, 9} axes={-1} -> {10, 7}
  RUN_REDUCE_D_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), std::vector<int64_t>({-1}),
                    false, gert::SymbolShape({ge::Symbol(10), ge::Symbol(7)}), ge::GRAPH_SUCCESS);

  // keep_dims=false  {10, 7, 9} axes={} -> {10, 7, 9}
  RUN_REDUCE_D_TEST(gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), std::vector<int64_t>({}), false,
                    gert::SymbolShape({ge::Symbol(10), ge::Symbol(7), ge::Symbol(9)}), ge::GRAPH_SUCCESS);

  // axes not in dim num, check return PARAM_INVALID
  RUN_REDUCE_D_TEST(gert::SymbolShape({s3, s2, s1, s0}), std::vector<int64_t>({999}), true,
                    gert::SymbolShape({s3, kOne, kOne, s0}), PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceSumD) {
  TestForReduceD("reduceSumD", "ReduceSumD");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceMaxD) {
  TestForReduceD("reduceMaxD", "ReduceMaxD");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceMinD) {
  TestForReduceD("reduceMinD", "ReduceMinD");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceMeanD) {
  TestForReduceD("reduceMeanD", "ReduceMeanD");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceProdD) {
  TestForReduceD("reduceProdD", "ReduceProdD");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceAllD) {
  TestForReduceD("reduceAllD", "ReduceAllD");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReduceAnyD) {
  TestForReduceD("reduceAnyD", "ReduceAnyD");
}

/**
 * 测试场景：验证 LpNormV2 符号化shape推导对 axes/keepdim 属性的处理。
 * 测试输入：输入 x 的符号 shape 为 {s0, s1, s2}（rank 3），axes/keepdim 属性取值见各用例。
 * 期望输出：axes 指定/为空、keepdim 为 true/false 时分别得到保留秩或删除维度后的输出 shape；
 *          axes 越界时返回 PARAM_INVALID。
 */
static void TestForLpNormV2(const std::string &op_name, const std::string &op_type) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));

  auto kOne = ge::Symbol(1);

  auto func = GetInferFunc(op_type);
  ASSERT_TRUE(func != nullptr);

  // keepdim=true  {s0, s1, s2} axes={2}    -> {s0, s1, 1}
  RUN_LPNORMV2_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({2}), true, gert::SymbolShape({s0, s1, kOne}),
                    GRAPH_SUCCESS);

  // keepdim=true  {s0, s1, s2} axes={-1}   -> {s0, s1, 1}
  RUN_LPNORMV2_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({-1}), true,
                    gert::SymbolShape({s0, s1, kOne}), GRAPH_SUCCESS);

  // keepdim=false {s0, s1, s2} axes={2}    -> {s0, s1}
  RUN_LPNORMV2_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({2}), false, gert::SymbolShape({s0, s1}),
                    GRAPH_SUCCESS);

  // keepdim=false {s0, s1, s2} axes={0, 2} -> {s1}
  RUN_LPNORMV2_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({0, 2}), false, gert::SymbolShape({s1}),
                    GRAPH_SUCCESS);

  // keepdim=false {s0, s1, s2} axes={}     -> {}   (规约全部维度)
  RUN_LPNORMV2_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({}), false, gert::SymbolShape(),
                    GRAPH_SUCCESS);

  // keepdim=true  {s0, s1, s2} axes={}     -> {1, 1, 1}
  RUN_LPNORMV2_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({}), true,
                    gert::SymbolShape({kOne, kOne, kOne}), GRAPH_SUCCESS);

  // keepdim=true  {s0, s1, s2} axes={999}  -> PARAM_INVALID (越界)
  RUN_LPNORMV2_TEST(gert::SymbolShape({s0, s1, s2}), std::vector<int64_t>({999}), true,
                    gert::SymbolShape({s0, s1, kOne}), PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLpNormV2) {
  TestForLpNormV2("lpNormV2", "LpNormV2");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSelect) {
  auto func = GetInferFunc("Select");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));

  auto condition = gert::SymbolShape({s0, s1});
  auto input_shape0 = gert::SymbolShape({s0, s1});
  auto input_shape1 = gert::SymbolShape({s0, s1});
  InferSymbolShapeContextTestBuilder builder("Select", "select");
  {
    // 全相等
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 5));
    auto condition = gert::SymbolShape({s0, s1});
    auto input_shape0 = gert::SymbolShape({s2, s3});
    auto input_shape1 = gert::SymbolShape({s4, s5});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(guard_infos.size(), 4);
    const std::set<std::string> expect_guard = {"ExpectEq(s1, s5)", "ExpectEq(s0, s4)", "ExpectEq(s3, s5)",
                                                "ExpectEq(s2, s4)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end());
    }
  }
  {
    // condition维度数量为1且等于输入的第0维度
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 5));
    auto condition = gert::SymbolShape({s0});
    auto input_shape0 = gert::SymbolShape({s2, s3});
    auto input_shape1 = gert::SymbolShape({s4, s5});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(guard_infos.size(), 3);
    const std::set<std::string> expect_guard = {"ExpectEq(s0, s4)", "ExpectEq(s3, s5)", "ExpectEq(s2, s4)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end());
    }
  }
  {
    // condition维度数量为0
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 5));
    auto condition = gert::SymbolShape({});
    auto input_shape0 = gert::SymbolShape({s2, s3});
    auto input_shape1 = gert::SymbolShape({s4, s5});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(guard_infos.size(), 2);
    const std::set<std::string> expect_guard = {"ExpectEq(s3, s5)", "ExpectEq(s2, s4)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end());
    }
  }
  {
    // condition维度数量不为0或1且维度数量不等于后面的输入
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 5));
    auto s6 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 6));
    auto s7 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 7));
    auto condition = gert::SymbolShape({s0, s1});
    auto input_shape0 = gert::SymbolShape({s2, s3, s4});
    auto input_shape1 = gert::SymbolShape({s5, s6, s7});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(guard_infos.size(), 3);
    const std::set<std::string> expect_guard = {"ExpectEq(s2, s5)", "ExpectEq(s3, s6)", "ExpectEq(s4, s7)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end());
    }
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTile) {
  auto func = GetInferFunc("Tile");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("Tile", "tile");

  // 场景1: 输入shape和重复次数大小相等
  // 输入shape{s0, s1}, 重复次数[2, 3]
  // 期望输出shape{s0*2, s1*3}
  auto input_shape = gert::SymbolShape({s0, s1});
  std::vector<ge::Expression> multiples = {Symbol(2), Symbol(3)};
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &multiples)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0 * ge::Symbol(2), s1 * ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 场景2：输入shape大于重复次数大小
  // 输入shape{s0, s1, s2}, 重复次数[2, 3]
  // 期望输出shape{s0*1, s1*2, s2*3}
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1, s2});
  multiples = {Symbol(2), Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &multiples)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({s0 * ge::Symbol(1), s1 * ge::Symbol(2), s2 * ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 场景2：输入shape小于重复次数大小
  // 输入shape{s0, s1}, 重复次数[2, 3, 4]
  // 期望输出shape{1*2, s0*3, s1*4}
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1});
  multiples = {Symbol(2), Symbol(3), Symbol(4)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &multiples)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({ge::Symbol(1) * ge::Symbol(2), s0 * ge::Symbol(3), s1 * ge::Symbol(4)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // test no symbol value
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1, s2});
  multiples = {Symbol(2), Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, nullptr)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTileD) {
  auto func = GetInferFunc("TileD");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("TileD", "tile");

  // 场景1: 输入shape和重复次数大小相等
  // 输入shape{s0, s1}, 重复次数[2, 3]
  // 期望输出shape{s0*2, s1*3}
  auto input_shape = gert::SymbolShape({s0, s1});
  std::vector<int64_t> multiples = {2, 3};
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("multiples");
  AttrUtils::SetListInt(op_descPtr, "multiples", multiples);
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0 * ge::Symbol(2), s1 * ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 场景2：输入shape大于重复次数大小
  // 输入shape{s0, s1, s2}, 重复次数[2, 3]
  // 期望输出shape{s0*1, s1*2, s2*3}
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1, s2});
  multiples = {2, 3};
  op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("multiples");
  AttrUtils::SetListInt(op_descPtr, "multiples", multiples);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({s0 * ge::Symbol(1), s1 * ge::Symbol(2), s2 * ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 场景3：输入shape小于重复次数大小
  // 输入shape{s0, s1}, 重复次数[2, 3, 4]
  // 期望输出shape{1*2, s0*3, s1*4}
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1});
  multiples = {2, 3, 4};
  op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("multiples");
  AttrUtils::SetListInt(op_descPtr, "multiples", multiples);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({ge::Symbol(1) * ge::Symbol(2), s0 * ge::Symbol(3), s1 * ge::Symbol(4)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTranpose) {
  // input_0 data
  // input_1 perm
  // attr0 inserted_by_fe
  auto func = GetInferFunc("Transpose");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("Transpose", "transpose");
  // 1. 异常场景1：perm的维度跟输入维度不同
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("_inserted_by_fe");
  AttrUtils::SetInt(op_desc, "_inserted_by_fe", 0);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  std::vector<ge::Expression> symbol_value = {Symbol(1), Symbol(0), Symbol(2)};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 2. 正常场景1：inserted_by_fe == 0
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("_inserted_by_fe");
  AttrUtils::SetInt(op_desc, "_inserted_by_fe", 0);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  symbol_value = {Symbol(2), Symbol(0), Symbol(1)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto in_shape = infer_context->GetInputSymbolShape(0);
  auto out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), in_shape->GetDimNum());
  // dim1
  ASSERT_EQ(out_shape->GetDim(0), in_shape->GetDim(2));
  // dim2
  ASSERT_EQ(out_shape->GetDim(1), in_shape->GetDim(0));
  // dim3
  ASSERT_EQ(out_shape->GetDim(2), in_shape->GetDim(1));
  // 3. 正常场景2：inserted_by_fe != 0
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("_inserted_by_fe");
  AttrUtils::SetInt(op_desc, "_inserted_by_fe", -1);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  symbol_value = {Symbol(1), Symbol(0), Symbol(2)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  in_shape = infer_context->GetInputSymbolShape(0);
  out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), in_shape->GetDimNum());
  // dim1
  ASSERT_EQ(out_shape->GetDim(0), in_shape->GetDim(0));
  // dim2
  ASSERT_EQ(out_shape->GetDim(1), in_shape->GetDim(1));
  // dim3
  ASSERT_EQ(out_shape->GetDim(2), in_shape->GetDim(2));

  // test no symbol value
  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, nullptr)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);

  // 4. perm 值存在但非 const（运行时确定的符号），应返回 UNSUPPORTED 走 fallback
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("_inserted_by_fe");
  AttrUtils::SetInt(op_desc, "_inserted_by_fe", 0);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  symbol_value = {Symbol("p0"), Symbol("p1"), Symbol("p2")};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTranposeD) {
  // input_0 data
  // attr0 perm
  // attr1 perm_num
  auto func = GetInferFunc("TransposeD");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("TransposeD", "transposeD");
  // 1. 异常场景1：perm的维度跟输入维度不同
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("perm");
  std::vector<int64_t> perm_list0 = {1, 2, 0};
  AttrUtils::SetListInt(op_desc, "perm", perm_list0);
  op_desc->AddInputDesc(GeTensorDesc());
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 2. 正常场景1：perm=[1, 2, 0]
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("perm");
  std::vector<int64_t> perm_list1 = {1, 2, 0};
  AttrUtils::SetListInt(op_desc, "perm", perm_list1);
  op_desc->AddInputDesc(GeTensorDesc());
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto in_shape = infer_context->GetInputSymbolShape(0);
  auto out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), in_shape->GetDimNum());
  // dim1
  ASSERT_EQ(out_shape->GetDim(0), in_shape->GetDim(1));
  // dim2
  ASSERT_EQ(out_shape->GetDim(1), in_shape->GetDim(2));
  // dim3
  ASSERT_EQ(out_shape->GetDim(2), in_shape->GetDim(0));
  builder.Destroy();
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReshape) {
  auto func = GetInferFunc("Reshape");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Reshape", "reshape");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 5));
  // 1. 异常场景：shape为0的下标大于输入数据的维度
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));

  std::vector<ge::Expression> symbol_value = {Symbol(1), Symbol(2), Symbol(0)};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 2. 异常场景：shape里的常量符号不为int32或者int64
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));

  symbol_value = {Symbol(1.1), Symbol(2), Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  // 3. 异常场景：shape里有多个-1
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));

  symbol_value = {Symbol(1), Symbol(-1), Symbol(-1)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 4. 异常场景：shape的长度为0
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));

  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, {})
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDimNum(), 0);
  // 5. 输入总元素数为符号表达式时保留符号商，并登记整除 guard
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  symbol_value = {Symbol(1), Symbol(-1), Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDimNum(), 3);
  EXPECT_EQ(out_shape->GetDim(0), Symbol(1));
  EXPECT_EQ(out_shape->GetDim(1), (s0 * s1 * s2) / Symbol(3));
  EXPECT_EQ(out_shape->GetDim(2), Symbol(3));
  EXPECT_TRUE(shape_env.HasSymbolAssertInfo(sym::Eq(sym::Mod(s0 * s1 * s2, Symbol(3)), kSymbolZero)));
  // 6. 正常场景：不含-1
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));

  symbol_value = {Symbol(1), Symbol(0), Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s3}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), 3);
  ASSERT_EQ(out_shape->GetDim(0), Symbol(1));
  ASSERT_EQ(out_shape->GetDim(1), infer_context->GetInputSymbolShape(0)->GetDim(1));
  ASSERT_EQ(out_shape->GetDim(2), Symbol(3));

  // 7. 正常场景，包含符号
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));

  symbol_value = {Symbol(1), s4, Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s3}))
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), 3);
  ASSERT_EQ(out_shape->GetDim(0), Symbol(1));
  ASSERT_EQ(out_shape->GetDim(1), s4);
  ASSERT_EQ(out_shape->GetDim(2), Symbol(3));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReshapeUnknownDim) {
  const auto infer = GetInferFunc("Reshape");
  const auto compute = SymbolicKernelFactory::GetInstance().Create("Reshape");
  ASSERT_NE(infer, nullptr);
  ASSERT_NE(compute, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  const auto length = shape_env.CreateSymbol(5575, MakeShared<InputShapeSource>(0, 0));
  const auto dynamic_one = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(1, 0));
  auto desc = ComGraphMakeShared<OpDesc>("reshape", "Reshape");
  ASSERT_NE(desc, nullptr);
  desc->AddInputDesc(GeTensorDesc());
  desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  desc->AddOutputDesc(GeTensorDesc());
  auto check = [&](const char *name, const Expression &total, const std::vector<Expression> &target, graphStatus status,
                   const gert::SymbolShape &expected = {}, const Expression *expected_assert = nullptr,
                   const Expression *expected_check = nullptr) {
    SCOPED_TRACE(name);
    gert::SymbolTensor data, shape;
    data.SetOriginSymbolShape(gert::SymbolShape({total}));
    shape.SetOriginSymbolShape(gert::SymbolShape({Symbol(static_cast<int64_t>(target.size()))}));
    SymbolicInferUtil::SetSymbolicValues(shape, target);
    ASSERT_FALSE(data.HasValue());
    for (bool use_kernel : {false, true}) {
      SCOPED_TRACE(use_kernel ? "kernel" : "callback");
      const size_t assert_num_before = shape_env.GetAllSymbolAssertInfos().size();
      const size_t check_num_before = shape_env.GetAllSymbolCheckInfos().size();
      const bool assert_existed = expected_assert != nullptr && shape_env.HasSymbolAssertInfo(*expected_assert);
      const bool check_existed = expected_check != nullptr && shape_env.HasSymbolCheckInfo(*expected_check);
      gert::SymbolTensor output;
      auto holder = gert::KernelRunContextBuilder()
                        .Inputs(std::vector<void *>{&data, &shape})
                        .Outputs(std::vector<void *>{&output})
                        .Build(desc);
      ASSERT_NE(holder.context_, nullptr);
      auto context = reinterpret_cast<gert::InferSymbolComputeContext *>(holder.context_);
      ASSERT_EQ(use_kernel ? compute(context) : infer(context), status);
      if (status == GRAPH_SUCCESS) {
        EXPECT_EQ(output.GetOriginSymbolShape(), expected);
        EXPECT_FALSE(output.HasValue());
      }
      if (expected_assert != nullptr) {
        EXPECT_TRUE(shape_env.HasSymbolAssertInfo(*expected_assert));
        const auto serialized = expected_assert->Serialize();
        const auto deserialized = Expression::Deserialize(serialized.get());
        ASSERT_TRUE(deserialized.IsValid());
        EXPECT_EQ(std::string(deserialized.Serialize().get()), std::string(serialized.get()));
      }
      if (expected_check != nullptr) {
        EXPECT_TRUE(shape_env.HasSymbolCheckInfo(*expected_check));
      }
      EXPECT_EQ(shape_env.GetAllSymbolAssertInfos().size(),
                assert_num_before + ((expected_assert != nullptr && !assert_existed) ? 1UL : 0UL));
      EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(),
                check_num_before + ((expected_check != nullptr && !check_existed) ? 1UL : 0UL));
    }
  };
  check("flatten dynamic input", length, {Symbol(-1)}, GRAPH_SUCCESS, {length});
  check("unit denominator", length, {Symbol(1), Symbol(-1)}, GRAPH_SUCCESS, {Symbol(1), length});
  const Expression dynamic_div_assert = sym::Eq(sym::Mod(Symbol(36), dynamic_one), kSymbolZero);
  const Expression dynamic_div_check = sym::Gt(dynamic_one, kSymbolZero);
  check("dynamic denominator with unit hint", Symbol(36), {dynamic_one, Symbol(-1)}, GRAPH_SUCCESS,
        {dynamic_one, Symbol(36) / dynamic_one}, &dynamic_div_assert, &dynamic_div_check);
  const Expression divisible_assert = sym::Eq(sym::Mod(length, Symbol(5)), kSymbolZero);
  check("divisible hint only", length, {Symbol(5), Symbol(-1)}, GRAPH_SUCCESS, {Symbol(5), length / Symbol(5)},
        &divisible_assert);
  const auto rows = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(2, 0));
  const auto cols = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(2, 1));
  const Expression product = rows * cols;
  const Expression product_check = sym::Gt(cols, kSymbolZero);
  // product / cols 约分后 denom = 1，Mod(rows, 1) == 0 恒成立，不再产生冗余整除 assert。
  check("dynamic product cancellation", product, {Symbol(-1), cols}, GRAPH_SUCCESS, {rows, cols}, nullptr,
        &product_check);
  check("integer quotient", Symbol(36), {Symbol(2), Symbol(-1)}, GRAPH_SUCCESS, {Symbol(2), Symbol(18)});
  check("nonintegral quotient", Symbol(15), {Symbol(4), Symbol(-1)}, UNSUPPORTED);
  check("target without hint", Symbol(36), {Symbol("target_without_hint"), Symbol(3)}, UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSqueeze) {
  const auto func = GetInferFunc("Squeeze");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("Squeeze", "squeeze");

  // 正常场景1：不传入axis值，压缩所有维度值等于1的维度
  // input_shape={s0, 1, s1, 1}  axis={}
  // 期望out_shape={s0, s1}
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto input_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(1)});
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", {});
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 正常场景2：传入axis且所要压缩的维度值等于1
  // input_shape={s0, 1, s1, 1}  axis={1，3}
  // 期望out_shape={s0, s1}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", {1, 3});
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({s0, s1});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 异常场景1：传入axis, 要压缩的维度值不等于1
  // input_shape={s0, 1, s1, 2}  axis={3}
  // 推导失败
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(2)});
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", {3});
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), GRAPH_PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSqueezeV3) {
  const auto func = GetInferFunc("SqueezeV3");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("SqueezeV3", "squeezeV3");

  // 正常场景1：不传入axes值，压缩所有维度值等于1的维度
  // 入参input_shape={s0, 1, s1, 1}  axes={}
  // 期望out_shape={s0, s1}
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto input_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(1)});
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 正常场景2：传入axis且所要压缩的维度值等于1
  // 入参input_shape={s0, 1, s1, 1}  axes={3}
  // 期望out_shape={s0, 1, s1}
  builder.Destroy();
  auto axes_shape = gert::SymbolShape({ge::Symbol(1)});
  auto axes = std::vector<Expression>{Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(axes_shape, true, &axes)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({s0, ge::Symbol(1), s1});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 异常场景1：传入axis, 要压缩的维度值不等于1
  // 入参input_shape={s0, 1, s1, 2}  axes={3}
  // 推导失败
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(2)});
  axes_shape = gert::SymbolShape({ge::Symbol(1)});
  axes = std::vector<Expression>{Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(axes_shape, true, &axes)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), GRAPH_PARAM_INVALID);

  // 异常场景2：传入axis, 要压缩的维度值超过输入的shape dim num + axis 的size
  // input_shape={s0, 1, s1, 2}  axes={5}
  // 推导失败
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(2)});
  axes_shape = gert::SymbolShape({ge::Symbol(1)});
  axes = std::vector<Expression>{Symbol(5)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(axes_shape, true, &axes)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), PARAM_INVALID);

  // 异常场景3：传入axis, 但是axis的值是{}
  // input_shape={s0, 1, s1, 2}  axes={}
  // 不支持推导
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(2)});
  axes_shape = gert::SymbolShape({ge::Symbol(1)});
  infer_context = builder.AppendInputSymbolTensor(input_shape).AppendInputSymbolTensor(axes_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);

  // 异常场景4：传入axis,但是axis的值不是常量，是符号化的值
  // input_shape={s0, 1, s1, 2}  axes={ge::Symbol(1)}
  // 不支持推导
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(2)});
  axes_shape = gert::SymbolShape({ge::Symbol(1)});
  axes = std::vector<Expression>{s0};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(axes_shape, true, &axes)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForUnSqueeze) {
  const auto func = GetInferFunc("Unsqueeze");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("UnSqueeze", "unSqueeze");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  // 正常场景1：不传入axis，输出shape等于输入shape
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", {});

  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1, s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 正常场景2：传入axis, 在对应维度上扩展新的维度1
  // input_shape={s0, s1, s2}, axis={1，3}
  // 期望out_shape={s0, 1, s1, 1， s2}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", {1, 3});

  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(1), s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 异常场景1：传入axis，axis的值超过输入的shape dim num + axis 的size
  // input_shape={s0, s1, s2}, axis={5}
  // 推导失败
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", {5});

  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForUnsqueezeV3) {
  const auto func = GetInferFunc("UnsqueezeV3");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("UnsqueezeV3", "unsqueezeV3");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  // 正常场景1：传入axes为空，输出shape等于输入shape
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto axes_shape = gert::SymbolShape({ge::Symbol(1)});
  auto axes = std::vector<Expression>{};
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(axes_shape, true, &axes)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1, s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 正常场景2：传入axes, 在对应维度上扩展新的维度1
  // 入参input_shape={s0, s1, s2}, axes={1，3}
  // 期望out_shape={s0, 1, s1, 1， s2}
  builder.Destroy();
  axes_shape = gert::SymbolShape({ge::Symbol(1), ge::Symbol(2)});
  axes = std::vector<Expression>{Symbol(1), Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(axes_shape, true, &axes)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({s0, ge::Symbol(1), s1, ge::Symbol(1), s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 异常场景1：传入axes，axes的值超过输入的shape dim num + axes 的size
  // 入参input_shape={s0, s1, s2}, axes={5}
  // 推导失败
  builder.Destroy();
  axes_shape = gert::SymbolShape({ge::Symbol(1), ge::Symbol(1)});
  axes = std::vector<Expression>{Symbol(5)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(axes_shape, true, &axes)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), PARAM_INVALID);

  // 异常场景2：传入axes, axes的值不是常量
  // 入参input_shape={s0, s1, s2}, axes={s0}
  // 不支持推导
  builder.Destroy();
  axes_shape = gert::SymbolShape({ge::Symbol(1)});
  axes = std::vector<Expression>{s0};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(axes_shape, true, &axes)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

static void EXPECT_GatherV2CommonTest(int64_t axis, int64_t batch_dims, graphStatus status = GRAPH_SUCCESS,
                                      const gert::SymbolShape &indices_shape = gert::SymbolShape(),
                                      const std::vector<ge::Expression> &indices_symbol_value = {},
                                      DataType dt = DT_INT32, bool add_axis = true) {
  auto func = GetInferFunc("GatherV2");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("GatherV2", "gatherv2");

  auto op_desc = builder.GetOrCreateOpDescPtr();
  // set batch_dims
  op_desc->AppendIrAttrName("batch_dims");
  AttrUtils::SetInt(op_desc, "batch_dims", batch_dims);

  // input0: x
  // input1: indices
  // input2: axis
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, dt));
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  // x shape: {s0, s1, s2}
  // indices shape: 函数入参输入, 可能是标量，向量，张量
  // axis: 常量，函数输入
  std::vector<ge::Expression> axis_symbolic_value = {Symbol(axis)};
  auto axis_symbolic_value_ptr = &axis_symbolic_value;
  if (!add_axis) {
    axis_symbolic_value_ptr = nullptr;
  }

  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                           .AppendInputSymbolTensor(indices_shape, false, &indices_symbol_value)
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, axis_symbolic_value_ptr)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), status);
  if (status != GRAPH_SUCCESS) {
    return;
  }
  auto input_x = infer_context->GetInputSymbolShape(0);
  auto input_indices = infer_context->GetInputSymbolShape(1);
  auto out_shape = infer_context->GetOutputSymbolShape(0);

  auto out_dim_num = static_cast<int64_t>(out_shape->GetDimNum());
  auto x_dim_num = static_cast<int64_t>(input_x->GetDimNum());
  auto indices_dim_num = static_cast<int64_t>(input_indices->GetDimNum());

  axis = axis < 0 ? axis + x_dim_num : axis;
  batch_dims = batch_dims < 0 ? batch_dims + indices_dim_num : batch_dims;
  // indices是标量
  if (indices_dim_num == 0) {
    ASSERT_EQ(out_dim_num, x_dim_num - 1);
    for (int64_t i = 0; i < out_dim_num; ++i) {
      if (i == axis) {
        continue;
      }
      ASSERT_EQ(out_shape->GetDim(i), input_x->GetDim(i));
    }
  }
  // indices是向量
  else if (indices_dim_num == 1) {
    ASSERT_EQ(out_dim_num, x_dim_num);
    for (int64_t i = 0; i < out_dim_num; ++i) {
      auto expect = input_x->GetDim(i);
      if (i == axis) {
        expect = input_indices->GetDim(0);
      }
      ASSERT_EQ(out_shape->GetDim(i), expect);
    }
  }
  // indices是张量
  else {
    int64_t expect_dim_num = (x_dim_num - 1) + (indices_dim_num - batch_dims);
    ASSERT_EQ(out_dim_num, expect_dim_num);
    int64_t i = 0;
    for (; i < axis; i++) {
      ASSERT_EQ(out_shape->GetDim(i), input_x->GetDim(i));
    }
    int64_t start_i = i;
    for (; i < axis + (indices_dim_num - batch_dims); i++) {
      ASSERT_EQ(out_shape->GetDim(i), input_indices->GetDim(batch_dims + (i - start_i)));
    }
    start_i = i;
    for (; i < expect_dim_num; i++) {
      ASSERT_EQ(out_shape->GetDim(i), input_x->GetDim(axis + 1 + (i - start_i)));
    }
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGathverV2) {
  // 异常情况
  // axis超过x的范围
  EXPECT_GatherV2CommonTest(4, 0, PARAM_INVALID);
  // batch_dims超过indices的范围
  EXPECT_GatherV2CommonTest(1, 1, PARAM_INVALID);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));

  // batch_dims大于axis
  auto indices_shape = gert::SymbolShape({s0, s1});
  EXPECT_GatherV2CommonTest(0, 1, PARAM_INVALID, indices_shape);
  // batch_dims大于x的维度
  indices_shape = gert::SymbolShape({s0, s1, s2, s3});
  EXPECT_GatherV2CommonTest(0, 3, PARAM_INVALID, indices_shape);

  // 正常情况
  // indices为标量
  EXPECT_GatherV2CommonTest(1, 0, GRAPH_SUCCESS, gert::SymbolShape(), {Symbol(1)});
  // indices为标量,且Dtype为int64
  EXPECT_GatherV2CommonTest(1, 0, GRAPH_SUCCESS, gert::SymbolShape(), {Symbol(1)}, DT_INT64);
  // indices为向量
  EXPECT_GatherV2CommonTest(1, 0, GRAPH_SUCCESS, gert::SymbolShape({s0}));
  // indices为张量
  EXPECT_GatherV2CommonTest(1, 1, GRAPH_SUCCESS, gert::SymbolShape({s0, s1, s2}));
  // axis、 batch_dims为负
  EXPECT_GatherV2CommonTest(-1, -1, GRAPH_SUCCESS, gert::SymbolShape({s0, s1, s2}));

  EXPECT_GatherV2CommonTest(0, 0, UNSUPPORTED, gert::SymbolShape({s0, s1, s2}), {}, DT_INT32, false);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForPack) {
  using namespace gert;
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  Symbol s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  Symbol s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  Symbol s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  Symbol s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  auto k1 = Symbol(1);
  auto k3 = Symbol(3);

  auto op_type = "Pack";
  auto op_name = "pack";
  auto attr_name = "axis";
  vector<SymbolShape> input_shapes;
  vector<SymbolShape> output_shapes;

  // 正常场景1: axis = 1 ,n=3, input shapes dims=3
  input_shapes = {SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1})};
  output_shapes = {SymbolShape({s0, k3, s2, s1})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 1, output_shapes, GRAPH_SUCCESS);

  // 正常场景2：axis = -1 ,n=3, input shapes dims=3
  input_shapes = {SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1})};
  output_shapes = {SymbolShape({s0, s2, s1, k3})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -1, output_shapes, GRAPH_SUCCESS);

  // 正常场景3：axis = 1 ,n=1, input shapes dims=1
  input_shapes = {SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, k1, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 1, output_shapes, GRAPH_SUCCESS);

  // 正常场景4：axis = 0 ,n=2, input shapes dims=0 标量场景
  input_shapes = {SymbolShape({}), SymbolShape({}), SymbolShape({})};
  output_shapes = {SymbolShape({k3})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 0, output_shapes, GRAPH_SUCCESS);

  // 异常场景1：输入axis超过dims范围  axis = 5 ,n=3, input shapes dims=3
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 5, output_shapes, PARAM_INVALID);

  // 异常场景2：输入axis超过dims范围负数越界  axis = -5 ,n=3, input shapes dims=3
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, -5, output_shapes, PARAM_INVALID);

  // 异常场景3：输入shape之间dims不相同  axis = 1 ,n=3, input shapes dims=3
  input_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s2, s3, s0}), SymbolShape({s2, s1, s0})};
  output_shapes = {SymbolShape({s2, s1, s0})};
  EXPECT_RUN_CONCATV2D_TEST(input_shapes, 1, output_shapes, GRAPH_PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForUnPack) {
  using namespace gert;
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));

  auto k1 = Symbol(1);
  auto k3 = Symbol(3);

  auto op_type = "Unpack";
  auto op_name = "unpack";
  auto attr_name = "axis";
  vector<SymbolShape> input_shapes;
  vector<SymbolShape> output_shapes;

  // 正常场景1: axis = 1 ,n=3, input shapes dims=4
  output_shapes = {SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1})};
  input_shapes = {SymbolShape({s0, k3, s2, s1})};
  EXPECT_RUN_UNPACK_TEST(input_shapes, 1, output_shapes, GRAPH_SUCCESS);

  // 正常场景2：axis = -1 ,n=3, input shapes dims=4
  output_shapes = {SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1}), SymbolShape({s0, s2, s1})};
  input_shapes = {SymbolShape({s0, s2, s1, k3})};
  EXPECT_RUN_UNPACK_TEST(input_shapes, -1, output_shapes, GRAPH_SUCCESS);

  // 正常场景3：axis = 1 ,n=1, input shapes dims=4
  output_shapes = {SymbolShape({s2, s1, s0})};
  input_shapes = {SymbolShape({s2, k1, s1, s0})};
  EXPECT_RUN_UNPACK_TEST(input_shapes, 1, output_shapes, GRAPH_SUCCESS);

  // 正常场景4：axis = 0 ,n=2, input shapes dims=1 拆分成标量场景
  output_shapes = {SymbolShape({}), SymbolShape({}), SymbolShape({})};
  input_shapes = {SymbolShape({k3})};
  EXPECT_RUN_UNPACK_TEST(input_shapes, 0, output_shapes, GRAPH_SUCCESS);

  // 异常场景1：输入axis超过dims范围  axis = 5 ,n=3, input shapes dims=3
  output_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0})};
  input_shapes = {SymbolShape({s2, s1, s0})};
  EXPECT_RUN_UNPACK_TEST(input_shapes, 5, output_shapes, PARAM_INVALID);

  // 异常场景2：输入axis超过dims范围负数越界  axis = -5 ,n=3, input shapes dims=3
  output_shapes = {SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0}), SymbolShape({s2, s1, s0})};
  input_shapes = {SymbolShape({s2, s1, s0})};
  EXPECT_RUN_UNPACK_TEST(input_shapes, -5, output_shapes, PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForExpandDims) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));

  auto kNeg1 = Symbol(-1);
  auto k0 = Symbol(0);
  auto k1 = Symbol(1);
  auto k2 = Symbol(2);
  auto k3 = Symbol(3);
  auto kNeg4 = Symbol(-4);

  auto op_type = "ExpandDims";
  auto op_name = "expandDims";

  // 正常场景1: axis = 0 ,input shape={3,2},output shape={1,3,2}
  vector input_shapes = {gert::SymbolShape({k3, k2})};
  vector data_depends = {gert::SymbolTensor({k1}, {k0})};
  vector output_shapes = {gert::SymbolShape({k1, k3, k2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends,
                                GRAPH_SUCCESS);  // 设置范围满足，复用已有SLICE_TEST宏定义

  // 正常场景2: axis = -1 ,input shape={s0,s1,s2},output shape={s0,s1,s2,1}
  input_shapes = {gert::SymbolShape({s0, s1, s2})};
  data_depends = {gert::SymbolTensor({k1}, {kNeg1})};
  output_shapes = {gert::SymbolShape({s0, s1, s2, k1})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 正常场景3: 边界场景axis = -4 ,input shape={s0,s1,s2},output shape={1，s0,s1,s2}
  input_shapes = {gert::SymbolShape({s0, s1, s2})};
  data_depends = {gert::SymbolTensor({k1}, {kNeg4})};
  output_shapes = {gert::SymbolShape({k1, s0, s1, s2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_SUCCESS);

  // 异常场景1: axis数量超过一个 axis = {1,2} ,input shape={s0,s1,s2},output shape={s0,s1,s2,1}
  input_shapes = {gert::SymbolShape({s0, s1, s2})};
  data_depends = {gert::SymbolTensor({k2}, {k0, k1})};
  output_shapes = {gert::SymbolShape({s0, s1, s2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_FAILED);

  // 异常场景2: axis值超过范围 axis = {3} ,input shape={s0,s1,s2},output shape={s0,s1,s2,1}
  input_shapes = {gert::SymbolShape({s0, s1})};
  data_depends = {gert::SymbolTensor({k1}, {k3})};
  output_shapes = {gert::SymbolShape({s0, s1})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, GRAPH_FAILED);

  // test no symbol value
  input_shapes = {gert::SymbolShape({k3, k2})};
  data_depends = {gert::SymbolTensor({k1})};
  output_shapes = {gert::SymbolShape({k1, k3, k2})};
  EXPECT_EXPECT_RUN_COMMON_TEST(input_shapes, output_shapes, data_depends, UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForPad) {
  const auto func = GetInferFunc("Pad");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("Pad", "pad");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  // 正常场景1： paddings 的shape是[n,2] n-input 的 dim number
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto paddings_shape = gert::SymbolShape({ge::Symbol(3), ge::Symbol(2)});
  auto paddings = std::vector<Expression>{Symbol(1), Symbol(2), Symbol(2), Symbol(1), Symbol(3), Symbol(3)};
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                           .OutputNum(1)
                           .Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  auto expect_shape = gert::SymbolShape(
      {s0 + ge::Symbol(1) + ge::Symbol(2), s1 + ge::Symbol(2) + ge::Symbol(1), s2 + ge::Symbol(3) + ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 异常场景1：paddings为空
  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

  // 异常场景2：paddings的shape的维度一不等于input的维度数
  builder.Destroy();
  paddings_shape = gert::SymbolShape({ge::Symbol(2), ge::Symbol(2)});
  paddings = std::vector<Expression>{Symbol(1), Symbol(2), Symbol(2), Symbol(1)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景3：paddings的shape的维度二不等于2
  builder.Destroy();
  paddings_shape = gert::SymbolShape({ge::Symbol(3), ge::Symbol(1)});
  paddings = std::vector<Expression>{Symbol(1), Symbol(2), Symbol(2)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // test no symbol value
  builder.Destroy();
  paddings_shape = gert::SymbolShape({ge::Symbol(3), ge::Symbol(1)});
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(paddings_shape, true, nullptr)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

/**
 * 测试场景：MirrorPad 根据 paddings 常量输入推导输出符号 Shape。
 * 测试输入：x=[s0,s1,s2]，paddings=[[1,2],[2,1],[3,3]]。
 * 期望输出：y=[s0+3,s1+3,s2+6]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMirrorPad) {
  const auto func = GetInferFunc("MirrorPad");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  const auto input_shape = gert::SymbolShape({s0, s1, s2});
  const auto paddings_shape = gert::SymbolShape({Symbol(3), Symbol(2)});
  const std::vector<Expression> paddings = {Symbol(1), Symbol(2), Symbol(2), Symbol(1), Symbol(3), Symbol(3)};
  InferSymbolShapeContextTestBuilder builder("MirrorPad", "mirror_pad");
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expect_shape =
      gert::SymbolShape({s0 + Symbol(1) + Symbol(2), s1 + Symbol(2) + Symbol(1), s2 + Symbol(3) + Symbol(3)});
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
}

static void BuildStridedSliceInferContext(InferSymbolShapeContextTestBuilder &builder,
                                          const std::initializer_list<Expression> &x_values,
                                          const std::vector<Expression> &begin_values,
                                          const std::vector<Expression> &end_values,
                                          const std::vector<Expression> &strides_values, int64_t start_mask = 0,
                                          int64_t end_mask = 0, int64_t ellipsis_mask = 0, int64_t new_axis_mask = 0,
                                          int64_t shrink_axis_maks = 0) {
  auto op_desc = builder.GetOrCreateOpDescPtr();
  // 设置各种mask
  op_desc->AppendIrAttrName("start_mask");
  op_desc->AppendIrAttrName("end_mask");
  op_desc->AppendIrAttrName("ellipsis_mask");
  op_desc->AppendIrAttrName("new_axis_mask");
  op_desc->AppendIrAttrName("shrink_axis_mask");
  AttrUtils::SetInt(op_desc, "start_mask", start_mask);
  AttrUtils::SetInt(op_desc, "end_mask", end_mask);
  AttrUtils::SetInt(op_desc, "ellipsis_mask", ellipsis_mask);
  AttrUtils::SetInt(op_desc, "new_axis_mask", new_axis_mask);
  AttrUtils::SetInt(op_desc, "shrink_axis_mask", shrink_axis_maks);

  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));

  builder
      .AppendInputSymbolTensor(gert::SymbolShape(x_values))                                                // input_x
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(begin_values.size())}), true, &begin_values)      // begin
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(end_values.size())}), true, &end_values)          // end
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(strides_values.size())}), true, &strides_values)  // strides
      .OutputNum(1);
}

static void BuildStridedSliceV3InferContext(InferSymbolShapeContextTestBuilder &builder,
                                            const std::initializer_list<Expression> &x_values,
                                            const std::vector<Expression> &begin_values,
                                            const std::vector<Expression> &end_values,
                                            const std::vector<Expression> &axes_values,
                                            const std::vector<Expression> &strides_values, bool with_axes,
                                            bool with_strides) {
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrInput("x", kIrInputRequired);
  op_desc->AppendIrInput("begin", kIrInputRequired);
  op_desc->AppendIrInput("end", kIrInputRequired);
  op_desc->AppendIrInput("axes", kIrInputOptional);
  op_desc->AppendIrInput("strides", kIrInputOptional);
  op_desc->AddInputDesc("x", GeTensorDesc());
  op_desc->AddInputDesc("begin", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  op_desc->AddInputDesc("end", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  if (with_axes) {
    op_desc->AddInputDesc("axes", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  }
  if (with_strides) {
    op_desc->AddInputDesc("strides", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  }

  builder.AppendInputSymbolTensor(gert::SymbolShape(x_values))
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(begin_values.size())}), true, &begin_values)
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(end_values.size())}), true, &end_values);
  if (with_axes) {
    builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(axes_values.size())}), true, &axes_values);
  }
  if (with_strides) {
    builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(strides_values.size())}), true, &strides_values);
  }
  builder.OutputNum(1);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSlice_1) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));

  auto c0 = Symbol(0);
  auto c1 = Symbol(1);
  auto c2 = Symbol(2);
  auto c3 = Symbol(3);
  auto c4 = Symbol(4);
  auto c5 = Symbol(5);
  auto c6 = Symbol(6);
  auto c7 = Symbol(7);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice");
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));
    // 稠密模式：begin end strides跟input长度相同
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3, c4}, {c5, c5, c5, c5, c5},
                                  {c1, c1, c1, c1, c1});
    auto infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    auto out_shape = infer_context->GetOutputSymbolShape(0);

    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1 - c1);
    ASSERT_EQ(out_shape->GetDim(2), s2 - c2);
    ASSERT_EQ(out_shape->GetDim(3), c0);
    ASSERT_EQ(out_shape->GetDim(4), c1);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 10);
    const std::set<std::string> expect_guard = {
        "ExpectLe(0, s0)", "ExpectLe(1, s1)", "ExpectLe(2, s2)", "ExpectLe(s0, 5)", "ExpectLe(s1, 5)",
        "ExpectLe(s2, 5)", "ExpectLe(s3, 5)", "ExpectLe(s3, 3)", "ExpectLe(4, s4)", "ExpectLe(5, s4)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end()) << iter.expr.Str().get();
    }
    const std::vector<SymbolCheckInfo> assert_guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_guard_infos.size(), 0);
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto cb1 = Symbol(128);
    auto cb2 = Symbol(512);
    // end需要截取,需要除以strides,然后向上取整测试用例
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {c3, c1, c7, c4, c6}, {c0, c0, c0, c0, c0}, {c1, c1, c6, c2, c7},
                                  {c1, c1, c2, c3, c4}, 0, 0, 0, 0, 0);
    auto infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    auto out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(1), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(2), Symbol(3));
    ASSERT_EQ(out_shape->GetDim(3), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(4), Symbol(2));
    // 当input长度小于begin，但是有new_axis,begin_mask,end_mask,strides不为1
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {cb1, cb1}, {c0, c0, c0, c0}, {c0, c0, c0, c0}, {c7, c7, c7, c7}, 3, 3, 0,
                                  12, 0);
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 4);
    ASSERT_EQ(out_shape->GetDim(0), Symbol(19));
    ASSERT_EQ(out_shape->GetDim(1), Symbol(19));
    ASSERT_EQ(out_shape->GetDim(2), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(3), Symbol(1));
    // 当input长度小于begin，但是有new_axis,begin_mask,end_mask,strides不为1
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {cb1, cb1}, {c0, c0, c0, c0}, {c0, c0, c0, c0}, {c3, c3, c3, c3}, 3, 3, 0,
                                  12, 0);
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 4);
    ASSERT_EQ(out_shape->GetDim(0), Symbol(43));
    ASSERT_EQ(out_shape->GetDim(1), Symbol(43));
    ASSERT_EQ(out_shape->GetDim(2), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(3), Symbol(1));
    // 当input长度小于begin，但是有new_axis,begin_mask,end_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {cb1, cb1}, {c0, c0, c0, c0}, {c0, c0, c0, c0}, {c1, c1, c1, c1}, 3, 3, 0,
                                  12, 0);
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);

    ASSERT_EQ(out_shape->GetDimNum(), 4);
    ASSERT_EQ(out_shape->GetDim(0), Symbol(128));
    ASSERT_EQ(out_shape->GetDim(1), Symbol(128));
    ASSERT_EQ(out_shape->GetDim(2), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(3), Symbol(1));
    // 当input长度小于begin，但是有new_axis,begin_mask,end_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {cb1, cb1}, {c0, c0, c0, c0}, {c0, c0, c0, c0}, {c1, c1, c1, c1}, 3, 3, 0,
                                  0b111001, 0);
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);

    ASSERT_EQ(out_shape->GetDimNum(), 4);
    ASSERT_EQ(out_shape->GetDim(0), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(1), Symbol(128));
    ASSERT_EQ(out_shape->GetDim(2), Symbol(0));
    ASSERT_EQ(out_shape->GetDim(3), Symbol(1));
    // 当input长度小于begin，但是有new_axis
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {cb1, cb2}, {c0, c0, c0}, {c0, c0, c0}, {c1, c1, c1}, 5, 5, 0, 2, 0);
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);

    ASSERT_EQ(out_shape->GetDimNum(), 3);
    ASSERT_EQ(out_shape->GetDim(0), Symbol(128));
    ASSERT_EQ(out_shape->GetDim(1), Symbol(1));
    ASSERT_EQ(out_shape->GetDim(2), Symbol(512));
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 0);
    const std::vector<SymbolCheckInfo> assert_guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_guard_infos.size(), 0);
  }
  {
    // 稀疏模式：begin end strides小于input的长度
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3}, {c5, c5, c5, c5}, {c1, c1, c1, c1});
    auto infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    auto out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1 - c1);
    ASSERT_EQ(out_shape->GetDim(2), s2 - c2);
    ASSERT_EQ(out_shape->GetDim(3), c0);
    ASSERT_EQ(out_shape->GetDim(4), s4);
    // 稀疏模式下ellipsis_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2}, {c5, c5, c5}, {c1, c1, c1}, 0, 0,
                                  static_cast<int64_t>(0b0010));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1);
    ASSERT_EQ(out_shape->GetDim(2), s2);
    ASSERT_EQ(out_shape->GetDim(3), s3);
    ASSERT_EQ(out_shape->GetDim(4), c3);
    // begin_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3, c4}, {c5, c5, c5, c5, c5},
                                  {c1, c1, c1, c1, c1}, static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1);
    ASSERT_EQ(out_shape->GetDim(2), s2);
    ASSERT_EQ(out_shape->GetDim(3), c0);
    ASSERT_EQ(out_shape->GetDim(4), c5);
    // end_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3, c4}, {c5, c5, c5, c5, c5},
                                  {c1, c1, c1, c1, c1}, 0, static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1 - c1);
    ASSERT_EQ(out_shape->GetDim(2), s2 - c2);
    ASSERT_EQ(out_shape->GetDim(3), c0);
    ASSERT_EQ(out_shape->GetDim(4), s4 - c4);
    // ellipsis_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3, c4}, {c5, c5, c5, c5, c5},
                                  {c1, c1, c1, c1, c1}, 0, 0, static_cast<int64_t>(0b00100));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1 - c1);
    ASSERT_EQ(out_shape->GetDim(2), s2);
    ASSERT_EQ(out_shape->GetDim(3), c0);
    ASSERT_EQ(out_shape->GetDim(4), c1);
    // new_axis_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3, c4}, {c5, c5, c5, c5, c5},
                                  {c1, c1, c1, c1, c1}, 0, 0, 0, static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 8);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), c1);
    ASSERT_EQ(out_shape->GetDim(3), c0);
    ASSERT_EQ(out_shape->GetDim(4), c1);
    ASSERT_EQ(out_shape->GetDim(5), s2);
    ASSERT_EQ(out_shape->GetDim(6), s3);
    ASSERT_EQ(out_shape->GetDim(7), s4);
    // shrink_axis_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3, c4}, {c5, c5, c5, c5, c5},
                                  {c1, c1, c1, c1, c1}, 0, 0, 0, 0, static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 2);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c0);
    // ellipsis_mask和new_axis_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3, c4}, {c5, c5, c5, c5, c5},
                                  {c1, c1, c1, c1, c1}, 0, 0, static_cast<int64_t>(0b00100),
                                  static_cast<int64_t>(0b01110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 7);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), s1);
    ASSERT_EQ(out_shape->GetDim(3), s2);
    ASSERT_EQ(out_shape->GetDim(4), s3);
    ASSERT_EQ(out_shape->GetDim(5), c1);
    ASSERT_EQ(out_shape->GetDim(6), c1);
    // ellipsis_mask和new_axis_mask
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3}, {c5, c5, c5, c5}, {c1, c1, c1, c1},
                                  0, 0, static_cast<int64_t>(0b0100), static_cast<int64_t>(0b1110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 7);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), s1);
    ASSERT_EQ(out_shape->GetDim(3), s2);
    ASSERT_EQ(out_shape->GetDim(4), s3);
    ASSERT_EQ(out_shape->GetDim(5), s4);
    ASSERT_EQ(out_shape->GetDim(6), c1);
    // 5个mask混合使用
    builder.Destroy();
    BuildStridedSliceInferContext(builder, {s0, s1, s2, s3, s4}, {c0, c1, c2, c3}, {c5, c5, c5, c5}, {c1, c1, c1, c1},
                                  static_cast<int64_t>(0b0010), static_cast<int64_t>(0b0010),
                                  static_cast<int64_t>(0b0100), static_cast<int64_t>(0b1101),
                                  static_cast<int64_t>(0b0111));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 6);
    ASSERT_EQ(out_shape->GetDim(0), c1);
    ASSERT_EQ(out_shape->GetDim(1), s1);
    ASSERT_EQ(out_shape->GetDim(2), s2);
    ASSERT_EQ(out_shape->GetDim(3), s3);
    ASSERT_EQ(out_shape->GetDim(4), s4);
    ASSERT_EQ(out_shape->GetDim(5), c1);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 14);
    const std::set<std::string> expect_guard = {
        "ExpectLe(0, s0)", "ExpectLe(0, s1)", "ExpectLe(0, s2)", "ExpectLe(1, s0)", "ExpectLe(1, s1)",
        "ExpectLe(2, s2)", "ExpectLe(2, s4)", "ExpectLe(4, s4)", "ExpectLe(s0, 5)", "ExpectLe(s1, 3)",
        "ExpectLe(s1, 5)", "ExpectLe(s2, 5)", "ExpectLe(s3, 3)", "ExpectLe(s3, 5)", "ExpectLe(5, s4)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end()) << iter.expr.Str().get();
    }
    // Non-negativity guards now register as check infos (EXPECT clamp form) instead of
    // assert infos; the assert set stays empty under the full-range-aware clamp.
    const std::vector<SymbolCheckInfo> assert_guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_guard_infos.size(), 0);
  }
}
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSlicewithBeginIsNull) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  // 设置各种mask
  op_desc->AppendIrAttrName("start_mask");
  op_desc->AppendIrAttrName("end_mask");
  op_desc->AppendIrAttrName("ellipsis_mask");
  op_desc->AppendIrAttrName("new_axis_mask");
  op_desc->AppendIrAttrName("shrink_axis_mask");
  AttrUtils::SetInt(op_desc, "start_mask", 0);
  AttrUtils::SetInt(op_desc, "end_mask", 0);
  AttrUtils::SetInt(op_desc, "ellipsis_mask", 0);
  AttrUtils::SetInt(op_desc, "new_axis_mask", 0);
  AttrUtils::SetInt(op_desc, "shrink_axis_mask", 0);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));

  auto c1 = Symbol(1);
  const std::vector<Expression> &end_values{c1};
  const std::vector<Expression> &strides_values{c1};
  builder
      .AppendInputSymbolTensor(gert::SymbolShape({c1}))                                // input_x
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(0)}), false)                  // begin
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &end_values)      // end
      .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &strides_values)  // strides
      .OutputNum(1);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceRejectsMultipleEllipsis) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_multiple_ellipsis");
  BuildStridedSliceInferContext(builder, {Symbol(5), Symbol(6)}, {Symbol(0), Symbol(0)}, {Symbol(5), Symbol(6)},
                                {Symbol(1), Symbol(1)}, 0, 0, 0b11);
  auto infer_context = builder.Build();
  ASSERT_NE(func(infer_context), SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceRejectsIndexBeyondRank) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_index_beyond_rank");
  BuildStridedSliceInferContext(builder, {Symbol(5), Symbol(6)}, {Symbol(0), Symbol(0), Symbol(0)},
                                {Symbol(5), Symbol(6), Symbol(1)}, {Symbol(1), Symbol(1), Symbol(1)});
  auto infer_context = builder.Build();
  ASSERT_NE(func(infer_context), SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceNegativeStride) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_negative_stride");
  BuildStridedSliceInferContext(builder, {Symbol(5)}, {Symbol(4)}, {Symbol(-1)}, {Symbol(-1)});
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            std::vector<Expression>{Symbol(0)});
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceNegativeStrideEndMask) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_negative_stride_end_mask");
  BuildStridedSliceInferContext(builder, {Symbol(5)}, {Symbol(4)}, {Symbol(-1)}, {Symbol(-1)}, 0, 1);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            std::vector<Expression>{Symbol(5)});
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceEmptyRange) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_empty_range");
  BuildStridedSliceInferContext(builder, {Symbol(5)}, {Symbol(4)}, {Symbol(2)}, {Symbol(1)});
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            std::vector<Expression>{Symbol(0)});
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceZeroDimEllipsis) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_zero_dim_ellipsis");
  BuildStridedSliceInferContext(builder, {Symbol(5), Symbol(6)}, {Symbol(0), Symbol(0), Symbol(1), Symbol(2)},
                                {Symbol(5), Symbol(6), Symbol(5), Symbol(6)},
                                {Symbol(1), Symbol(1), Symbol(1), Symbol(1)}, 0, 0, 0b0010, 0b0001);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol(1), Symbol(4), Symbol(4)}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceV3NegativeSymbolicStride) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto input_dim = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 0));
  auto negative_stride = shape_env.CreateSymbol(-2, MakeShared<InputShapeSource>(1, 0));

  auto func = GetInferFunc("StridedSliceV3");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSliceV3", "stridedslice_v3_negative_symbolic_stride");
  BuildStridedSliceV3InferContext(builder, {input_dim}, {Symbol(10)}, {Symbol(0)}, {Symbol(0)}, {negative_stride});

  auto infer_context = builder.Build();
  // A dynamic stride hint is only a representative value and cannot prove
  // the runtime direction.  Symbolic inference must fall back cleanly.
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceRejectsUnknownIndexSign) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_unknown_index_sign");
  BuildStridedSliceInferContext(builder, {Symbol(8)}, {Symbol("dynamic_begin")}, {Symbol(6)}, {Symbol(1)});
  auto infer_context = builder.Build();
  // 无 hint 的裸符号索引属异常场景（符号创建时强制登记值），断言报错而非静默回退
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceV3RejectsZeroStride) {
  auto func = GetInferFunc("StridedSliceV3");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSliceV3", "stridedslice_v3_zero_stride");
  BuildStridedSliceV3InferContext(builder, {Symbol(5)}, {Symbol(0)}, {Symbol(5)}, {Symbol(0)}, {Symbol(0)});

  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceV3OnlyStrides) {
  auto func = GetInferFunc("StridedSliceV3");
  ASSERT_NE(func, nullptr);
  // axes 缺省（不传），只传 strides：axes 应回退为 [0, 1, ..., rank-1]，
  // 且 strides 应被正确读取（而不是被误当成 axes）。
  InferSymbolShapeContextTestBuilder builder("StridedSliceV3", "stridedslice_v3_only_strides");
  BuildStridedSliceV3InferContext(builder, {Symbol(6), Symbol(8)}, {Symbol(0), Symbol(0)}, {Symbol(6), Symbol(8)}, {},
                                  {Symbol(2), Symbol(2)}, false, true);

  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol(3), Symbol(4)}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceV3OnlyAxes) {
  auto func = GetInferFunc("StridedSliceV3");
  ASSERT_NE(func, nullptr);
  // strides 缺省（不传），只传 axes：strides 应回退为全 1，axes 应被正确读取。
  InferSymbolShapeContextTestBuilder builder("StridedSliceV3", "stridedslice_v3_only_axes");
  BuildStridedSliceV3InferContext(builder, {Symbol(6), Symbol(8)}, {Symbol(2)}, {Symbol(6)}, {Symbol(0)}, {}, true,
                                  false);

  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol(4), Symbol(8)}));
}

/**
 * 测试场景：StridedSliceV3 的 begin 为运行期符号值（带 hint），end 为 INT64_MAX、stride=1。
 * 测试输入：x=[D]、begin=[b]（b 为符号值，hint=2）、end=[INT64_MAX]、axes=[0]、strides=[1]。
 * 期望输出：y=[D-b]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceV3SymbolicBegin) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto dim = shape_env.CreateSymbol(412, MakeShared<InputShapeSource>(0, 0));
  const auto begin = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));

  auto func = GetInferFunc("StridedSliceV3");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSliceV3", "stridedslice_v3_symbolic_begin");
  BuildStridedSliceV3InferContext(builder, {dim}, {begin}, {Symbol(static_cast<int64_t>(9223372036854775807LL))},
                                  {Symbol(0)}, {Symbol(1)});

  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{dim - begin}));
}

// begin 为无 hint 的裸符号：无法选择符号/clip 分支，断言 PARAM_INVALID
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceV3SymbolicBeginWithoutHint) {
  auto func = GetInferFunc("StridedSliceV3");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("StridedSliceV3", "stridedslice_v3_symbolic_begin_no_hint");
  BuildStridedSliceV3InferContext(builder, {Symbol(412)}, {Symbol("dynamic_begin")},
                                  {Symbol(static_cast<int64_t>(9223372036854775807LL))}, {Symbol(0)}, {Symbol(1)});

  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), PARAM_INVALID);
}

void EXPECT_BatchMatMulV2TestCommon(const gert::SymbolShape &x1, const gert::SymbolShape &x2, bool adj_x1, bool adj_x2,
                                    const gert::SymbolShape &expect_out, graphStatus expect_status) {
  auto func = GetInferFunc("BatchMatMulV2");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("BatchMatMulV2", "batchmatmulv2");

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("adj_x1");
  op_desc->AppendIrAttrName("adj_x2");
  AttrUtils::SetBool(op_desc, "adj_x1", adj_x1);
  AttrUtils::SetBool(op_desc, "adj_x2", adj_x2);

  auto infer_context = builder.AppendInputSymbolTensor(x1).AppendInputSymbolTensor(x2).OutputNum(1).Build();
  ASSERT_TRUE(func(infer_context) == expect_status);
  if (expect_status != GRAPH_SUCCESS) {
    return;
  }
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_TRUE(*out_shape == expect_out);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBatchMatMulV2) {
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));

    auto c1 = Symbol(1);
    // x1, x2仅有1维
    EXPECT_BatchMatMulV2TestCommon(gert::SymbolShape({s0}), gert::SymbolShape({s0}), false, false,
                                   gert::SymbolShape({c1, c1}), GRAPH_SUCCESS);

    // 两个张量维度不同
    EXPECT_BatchMatMulV2TestCommon(gert::SymbolShape({s0, s1, s2, s3, s4}), gert::SymbolShape({s2, s4, s3}), false,
                                   false, gert::SymbolShape({s0, s1, s2, s3, s3}), GRAPH_SUCCESS);

    EXPECT_BatchMatMulV2TestCommon(gert::SymbolShape({s2, s4, s3}), gert::SymbolShape({s0, s1, s2, s3, s4}), false,
                                   false, gert::SymbolShape({s0, s1, s2, s4, s4}), GRAPH_SUCCESS);

    EXPECT_BatchMatMulV2TestCommon(gert::SymbolShape({c1, s4, s3}), gert::SymbolShape({s0, s1, s2, s3, s4}), false,
                                   false, gert::SymbolShape({s0, s1, s2, s4, s4}), GRAPH_SUCCESS);

    // adj为true
    EXPECT_BatchMatMulV2TestCommon(gert::SymbolShape({s0, s1, s2, s3, s4}), gert::SymbolShape({s2, s4, s3}), true, true,
                                   gert::SymbolShape({s0, s1, s2, s4, s4}), GRAPH_SUCCESS);
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));
    auto kThree = ge::Symbol(3);

    EXPECT_BatchMatMulV2TestCommon(gert::SymbolShape({s0, kThree, s1}), gert::SymbolShape({s2, s3, s4}), false, false,
                                   gert::SymbolShape({s2, kThree, s4}), GRAPH_SUCCESS);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 1);
    const std::set<std::string> expect_guard = {"ExpectEq(1, s0)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end());
    }
    const std::vector<SymbolCheckInfo> assert_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_infos.size(), 1);
    const std::set<std::string> assert_guard = {"ExpectEq(s1, s3)"};
    for (auto &iter : assert_infos) {
      EXPECT_NE(assert_guard.find(std::string(iter.expr.Str().get())), assert_guard.end());
    }
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeTestCommon) {
  int64_t value = 0;
  gert::SymbolTensor tensor;
  tensor.SetValueCount(1UL);
  tensor.SetValue(0UL, ge::Symbol(1));
  EXPECT_EQ(ge::SymbolicInferUtil::TryGetConstInt(tensor.GetValue(0), value), ge::GRAPH_SUCCESS);
  // 非整数常量（如 DT_FLOAT 符号化的 RealDouble/Rational）降级而非断言
  tensor.SetValue(0UL, ge::Expression(ge::Symbol(1.5F)));
  EXPECT_NE(ge::SymbolicInferUtil::TryGetConstInt(tensor.GetValue(0), value), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatmulV2) {
  auto func = GetInferFunc("MatMulV2");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("MatMulV2", "matMulV2");

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("transpose_x1");
  op_desc->AppendIrAttrName("transpose_x2");
  AttrUtils::SetBool(op_desc, "transpose_x1", true);
  AttrUtils::SetBool(op_desc, "transpose_x2", true);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));

  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s3, s0}))
                           .OutputNum(1)
                           .Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  auto output_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(output_shape->GetDimNum(), 2);
  ASSERT_EQ(output_shape->GetDim(0), s1);
  ASSERT_EQ(output_shape->GetDim(1), s3);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConcatV2) {
  ConcatV2Test("ConcatV2");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConcat) {
  ConcatV2Test("Concat");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForPadD) {
  const auto func = GetInferFunc("PadD");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("PadD", "padd");
  // 正常场景1： paddings 的shape是[n,2] n-input 的 dim number
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  std::vector<vector<int64_t>> paddings = {{1, 2}, {2, 1}, {3, 3}};
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("paddings");
  AttrUtils::SetListListInt(op_descPtr, "paddings", paddings);
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape(
      {s0 + ge::Symbol(1) + ge::Symbol(2), s1 + ge::Symbol(2) + ge::Symbol(1), s2 + ge::Symbol(3) + ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  //
  // 异常场景1：paddings为空
  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景2：paddings的shape的维度一不等于input的维度数
  builder.Destroy();
  paddings = {{1, 2}, {2, 1}};
  op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("paddings");
  AttrUtils::SetListListInt(op_descPtr, "paddings", paddings);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景3：paddings的shape的维度二不等于2
  builder.Destroy();
  paddings = {{1}, {2}, {3}};
  op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("paddings");
  AttrUtils::SetListListInt(op_descPtr, "paddings", paddings);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSplitD) {
  // INPUT
  // ATTR split_dim
  // ATTR num_split
  auto func = GetInferFunc("SplitD");
  ASSERT_TRUE(func != nullptr);
  // 1. input_shape是null
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));

  InferSymbolShapeContextTestBuilder builder("SplitD", "splitd");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  // 2. 不存在attr
  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 3. num_split不是正数
  builder.Destroy();
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", 1);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", -1);
  // std::vector<ge::Expression> symbol_value = {Symbol(1)};
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 4. split_num不合法
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", 3);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 5. 正常split_dim = 1
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", 1);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto output_shape0 = infer_context->GetOutputSymbolShape(0);
  auto output_shape1 = infer_context->GetOutputSymbolShape(1);
  auto in_shape = infer_context->GetInputSymbolShape(0);
  ASSERT_EQ(in_shape->GetDimNum(), output_shape0->GetDimNum());
  ASSERT_EQ(in_shape->GetDimNum(), output_shape1->GetDimNum());

  // dim 1
  ASSERT_EQ(in_shape->GetDim(0), output_shape0->GetDim(0));
  ASSERT_EQ(in_shape->GetDim(0), output_shape1->GetDim(0));
  // dim 2
  auto dim2_expect = in_shape->GetDim(1) / ge::Symbol(2);
  ASSERT_EQ(dim2_expect, output_shape0->GetDim(1));
  ASSERT_EQ(dim2_expect, output_shape1->GetDim(1));

  // 6. 正常split_dim = -2
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", -2);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 2);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  output_shape0 = infer_context->GetOutputSymbolShape(0);
  output_shape1 = infer_context->GetOutputSymbolShape(1);
  in_shape = infer_context->GetInputSymbolShape(0);
  ASSERT_EQ(in_shape->GetDimNum(), output_shape0->GetDimNum());
  ASSERT_EQ(in_shape->GetDimNum(), output_shape1->GetDimNum());

  // dim 1
  auto dim1_expect = in_shape->GetDim(0) / ge::Symbol(2);
  ASSERT_EQ(dim1_expect, output_shape0->GetDim(0));
  ASSERT_EQ(dim1_expect, output_shape1->GetDim(0));
  // dim 2
  ASSERT_EQ(in_shape->GetDim(1), output_shape0->GetDim(1));
  ASSERT_EQ(in_shape->GetDim(1), output_shape1->GetDim(1));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSplitVD) {
  // input: data
  // attr: size_splits
  // attr: split_dim
  // attr: num_split
  auto func = GetInferFunc("SplitVD");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));

  InferSymbolShapeContextTestBuilder builder("SplitVD", "splitvd");
  // 1. num_split校验失败
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("size_splits");
  AttrUtils::SetListInt(op_desc, "size_splits", {1, -1, 2});
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", 0);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", -1);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 2. split_dim 校验失败
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("size_splits");
  AttrUtils::SetListInt(op_desc, "size_splits", {1, -1, 2});
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", 3);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 3);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 3. dynamic_value_num校验失败
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("size_splits");
  AttrUtils::SetListInt(op_desc, "size_splits", {1, -1, -1});
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", 1);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 3);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 4. 正常情况
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("size_splits");
  AttrUtils::SetListInt(op_desc, "size_splits", {1, -1, 2});
  op_desc->AppendIrAttrName("split_dim");
  AttrUtils::SetInt(op_desc, "split_dim", 1);
  op_desc->AppendIrAttrName("num_split");
  AttrUtils::SetInt(op_desc, "num_split", 3);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto output_shape0 = infer_context->GetOutputSymbolShape(0);
  auto output_shape1 = infer_context->GetOutputSymbolShape(1);
  auto output_shape2 = infer_context->GetOutputSymbolShape(2);
  auto in_shape = infer_context->GetInputSymbolShape(0);
  ASSERT_EQ(in_shape->GetDimNum(), output_shape0->GetDimNum());
  ASSERT_EQ(in_shape->GetDimNum(), output_shape1->GetDimNum());
  ASSERT_EQ(in_shape->GetDimNum(), output_shape2->GetDimNum());

  // dim 1
  ASSERT_EQ(in_shape->GetDim(0), output_shape0->GetDim(0));
  ASSERT_EQ(in_shape->GetDim(0), output_shape1->GetDim(0));
  ASSERT_EQ(in_shape->GetDim(0), output_shape2->GetDim(0));
  // dim 2
  ASSERT_EQ(Symbol(1), output_shape0->GetDim(1));
  ASSERT_EQ(in_shape->GetDim(1) - Symbol(3), output_shape1->GetDim(1));
  ASSERT_EQ(Symbol(2), output_shape2->GetDim(1));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLayerNorm) {
  const auto func = GetInferFunc("LayerNorm");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("LayerNorm", "layernorm");
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("begin_norm_axis");
  AttrUtils::SetInt(op_descPtr, "begin_norm_axis", -1);
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape1 = gert::SymbolShape({s0, s1, s2});
  auto expect_shape2 = gert::SymbolShape({s0, s1, Symbol(1)});
  auto expect_shape3 = gert::SymbolShape({s0, s1, Symbol(1)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape2);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), expect_shape3);
  // 异常场景：axis,不在范围内
  builder.Destroy();
  op_descPtr = builder.GetOrCreateOpDescPtr();
  op_descPtr->AppendIrAttrName("begin_norm_axis");
  AttrUtils::SetInt(op_descPtr, "begin_norm_axis", -5);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}
static void BuildStridedSliceDInferContext(InferSymbolShapeContextTestBuilder &builder,
                                           const std::initializer_list<Expression> &x_values,
                                           const std::vector<int64_t> &begin_values,
                                           const std::vector<int64_t> &end_values,
                                           const std::vector<int64_t> &strides_values, int64_t start_mask = 0,
                                           int64_t end_mask = 0, int64_t ellipsis_mask = 0, int64_t new_axis_mask = 0,
                                           int64_t shrink_axis_maks = 0) {
  auto op_desc = builder.GetOrCreateOpDescPtr();
  // 设置begin end stride
  op_desc->AppendIrAttrName("begin");
  op_desc->AppendIrAttrName("end");
  op_desc->AppendIrAttrName("strides");
  AttrUtils::SetListInt(op_desc, "begin", begin_values);
  AttrUtils::SetListInt(op_desc, "end", end_values);
  AttrUtils::SetListInt(op_desc, "strides", strides_values);
  // 设置各种mask
  op_desc->AppendIrAttrName("start_mask");
  op_desc->AppendIrAttrName("end_mask");
  op_desc->AppendIrAttrName("ellipsis_mask");
  op_desc->AppendIrAttrName("new_axis_mask");
  op_desc->AppendIrAttrName("shrink_axis_mask");
  AttrUtils::SetInt(op_desc, "start_mask", start_mask);
  AttrUtils::SetInt(op_desc, "end_mask", end_mask);
  AttrUtils::SetInt(op_desc, "ellipsis_mask", ellipsis_mask);
  AttrUtils::SetInt(op_desc, "new_axis_mask", new_axis_mask);
  AttrUtils::SetInt(op_desc, "shrink_axis_mask", shrink_axis_maks);

  op_desc->AddInputDesc(GeTensorDesc());

  builder
      .AppendInputSymbolTensor(gert::SymbolShape(x_values))  // input_x
      .OutputNum(1);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceD) {
  auto func = GetInferFunc("StridedSliceD");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(9, MakeShared<InputShapeSource>(0, 5));

  auto c0 = Symbol(0);
  auto c1 = Symbol(1);
  auto c2 = Symbol(2);
  auto c3 = Symbol(3);
  auto c4 = Symbol(4);
  auto c5 = Symbol(5);
  auto c6 = Symbol(6);
  InferSymbolShapeContextTestBuilder builder("StridedSliceD", "stridedsliceD");
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(9, MakeShared<InputShapeSource>(0, 5));
    // 稠密模式：begin end strides跟input长度相同
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1});
    auto infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    auto out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c4);
    ASSERT_EQ(out_shape->GetDim(2), c3);
    ASSERT_EQ(out_shape->GetDim(3), c2);
    ASSERT_EQ(out_shape->GetDim(4), c1);
    // new_axis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c3, c4, c5, c6}, {2, 1, 2, 3}, {2, 4, 5, 5}, {1, 1, 1, 1}, 0, 0, 0, 0);
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 4);
    ASSERT_EQ(out_shape->GetDim(0), c0);
    ASSERT_EQ(out_shape->GetDim(1), c3);
    ASSERT_EQ(out_shape->GetDim(2), c3);
    ASSERT_EQ(out_shape->GetDim(3), c2);
    // new_axis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c1, c2, c3, c4, c5}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1}, 0,
                                   0, 0, static_cast<int64_t>(0b11010));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 8);
    ASSERT_EQ(out_shape->GetDim(0), c1);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), c0);
    ASSERT_EQ(out_shape->GetDim(3), c1);
    ASSERT_EQ(out_shape->GetDim(4), c1);
    ASSERT_EQ(out_shape->GetDim(5), c3);
    ASSERT_EQ(out_shape->GetDim(6), c4);
    ASSERT_EQ(out_shape->GetDim(7), c5);
    // 稠密模式：begin end strides跟input长度相同
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c3, c2, c3}, {1, 0, 0}, {2, 2, 2}, {1, 1, 1});
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 3);
    ASSERT_EQ(out_shape->GetDim(0), c1);
    ASSERT_EQ(out_shape->GetDim(1), c2);
    ASSERT_EQ(out_shape->GetDim(2), c2);
    // 稀疏模式：begin end strides小于input的长度
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c1, c2, c3, c4, c5}, {0, 1, 2, 3}, {5, 5, 5, 5}, {1, 1, 1, 1});
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), c1);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), c1);
    ASSERT_EQ(out_shape->GetDim(3), c1);
    ASSERT_EQ(out_shape->GetDim(4), c5);
    // begin_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c1, c2, c3, c4, c5}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1},
                                   static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), c1);
    ASSERT_EQ(out_shape->GetDim(1), c2);
    ASSERT_EQ(out_shape->GetDim(2), c3);
    ASSERT_EQ(out_shape->GetDim(3), c1);
    ASSERT_EQ(out_shape->GetDim(4), c5);
    // end_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1}, 0,
                                   static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1 - c1);
    ASSERT_EQ(out_shape->GetDim(2), s2 - c2);
    ASSERT_EQ(out_shape->GetDim(3), c2);
    ASSERT_EQ(out_shape->GetDim(4), s4 - c4);
    // ellipsis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1}, 0,
                                   0, static_cast<int64_t>(0b00100));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c4);
    ASSERT_EQ(out_shape->GetDim(2), s2);
    ASSERT_EQ(out_shape->GetDim(3), c2);
    ASSERT_EQ(out_shape->GetDim(4), c1);
    // new_axis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1}, 0,
                                   0, 0, static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 8);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), c1);
    ASSERT_EQ(out_shape->GetDim(3), c2);
    ASSERT_EQ(out_shape->GetDim(4), c1);
    ASSERT_EQ(out_shape->GetDim(5), s2);
    ASSERT_EQ(out_shape->GetDim(6), s3);
    ASSERT_EQ(out_shape->GetDim(7), s4);
    // shrink_axis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1}, 0,
                                   0, 0, 0, static_cast<int64_t>(0b10110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 2);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c2);
    // 稀疏模式下ellipsis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2}, {5, 5, 5}, {1, 1, 1}, 0, 0,
                                   static_cast<int64_t>(0b0010));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 5);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), s1);
    ASSERT_EQ(out_shape->GetDim(2), s2);
    ASSERT_EQ(out_shape->GetDim(3), s3);
    ASSERT_EQ(out_shape->GetDim(4), c3);
    // ellipsis_mask和new_axis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3, 4}, {5, 5, 5, 5, 5}, {1, 1, 1, 1, 1}, 0,
                                   0, static_cast<int64_t>(0b00100), static_cast<int64_t>(0b01110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 7);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), s1);
    ASSERT_EQ(out_shape->GetDim(3), s2);
    ASSERT_EQ(out_shape->GetDim(4), s3);
    ASSERT_EQ(out_shape->GetDim(5), c1);
    ASSERT_EQ(out_shape->GetDim(6), c1);
    // ellipsis_mask和new_axis_mask
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3}, {5, 5, 5, 5}, {1, 1, 1, 1}, 0, 0,
                                   static_cast<int64_t>(0b0100), static_cast<int64_t>(0b1110));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 7);
    ASSERT_EQ(out_shape->GetDim(0), s0);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), s1);
    ASSERT_EQ(out_shape->GetDim(3), s2);
    ASSERT_EQ(out_shape->GetDim(4), s3);
    ASSERT_EQ(out_shape->GetDim(5), s4);
    ASSERT_EQ(out_shape->GetDim(6), c1);
    // 5个mask混合使用
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {s0, s1, s2, s3, s4}, {0, 1, 2, 3}, {5, 5, 5, 5}, {1, 1, 1, 1},
                                   static_cast<int64_t>(0b0010), static_cast<int64_t>(0b0010),
                                   static_cast<int64_t>(0b0100), static_cast<int64_t>(0b1101),
                                   static_cast<int64_t>(0b0111));
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 6);
    ASSERT_EQ(out_shape->GetDim(0), c1);
    ASSERT_EQ(out_shape->GetDim(1), s1);
    ASSERT_EQ(out_shape->GetDim(2), s2);
    ASSERT_EQ(out_shape->GetDim(3), s3);
    ASSERT_EQ(out_shape->GetDim(4), s4);
    ASSERT_EQ(out_shape->GetDim(5), c1);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 14);
    const std::set<std::string> expect_guard = {
        "ExpectLe(0, s0)", "ExpectLe(0, s1)", "ExpectLe(0, s2)", "ExpectLe(1, s0)", "ExpectLe(1, s1)",
        "ExpectLe(2, s2)", "ExpectLe(2, s4)", "ExpectLe(3, s1)", "ExpectLe(3, s3)", "ExpectLe(4, s4)",
        "ExpectLe(s0, 5)", "ExpectLe(5, s1)", "ExpectLe(5, s2)", "ExpectLe(5, s3)", "ExpectLe(5, s4)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end()) << iter.expr.Str().get();
    }
    // Non-negativity guards now register as check infos (EXPECT clamp form) instead of
    // assert infos; the assert set stays empty under the full-range-aware clamp.
    const std::vector<SymbolCheckInfo> assert_guard_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_guard_infos.size(), 0);
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    // 基础负数场景
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c3, c4, c5}, {0, 0, 0}, {-1, -1, -1}, {1, 1, 1});
    auto infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    auto out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 3);
    ASSERT_EQ(out_shape->GetDim(0), c2);
    ASSERT_EQ(out_shape->GetDim(1), c3);
    ASSERT_EQ(out_shape->GetDim(2), c4);
    // 负步长
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c3, c2, c3}, {2, 0, 0}, {0, 2, 3}, {-1, 1, 1});
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 3);
    ASSERT_EQ(out_shape->GetDim(0), c2);
    ASSERT_EQ(out_shape->GetDim(1), c2);
    ASSERT_EQ(out_shape->GetDim(2), c3);
    // 负步长和负索引
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c3, c2, c3}, {-1, -1, 0}, {0, 0, 3}, {-1, -1, 1});
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 3);
    ASSERT_EQ(out_shape->GetDim(0), c2);
    ASSERT_EQ(out_shape->GetDim(1), c1);
    ASSERT_EQ(out_shape->GetDim(2), c3);
    // 维度反向
    builder.Destroy();
    BuildStridedSliceDInferContext(builder, {c3, c2, c3}, {0, 1, 0}, {3, -1, 3}, {1, -1, 1});
    infer_context = builder.Build();
    ASSERT_EQ(func(infer_context), SUCCESS);
    out_shape = infer_context->GetOutputSymbolShape(0);
    ASSERT_EQ(out_shape->GetDimNum(), 3);
    ASSERT_EQ(out_shape->GetDim(0), c3);
    ASSERT_EQ(out_shape->GetDim(1), c0);
    ASSERT_EQ(out_shape->GetDim(2), c3);
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForClipByValue) {
  using namespace gert;
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 6));

  auto kOne = ge::Symbol(1);
  auto kTwo = ge::Symbol(2);
  auto k3 = ge::Symbol(3);
  auto k4 = ge::Symbol(4);
  auto k5 = ge::Symbol(5);
  auto op_type = "ClipByValue";
  auto op_name = "clipByValue";
  vector<SymbolShape> input_shapes;
  vector<SymbolShape> output_shapes;

  auto func = GetInferFunc("ClipByValue");
  ASSERT_TRUE(func != nullptr);
  // min和max为标量
  RUN_ClipByValue_TEST(gert::SymbolShape({s3, s4}), gert::SymbolShape({}), gert::SymbolShape({}),
                       gert::SymbolShape({s3, s4}), ge::GRAPH_SUCCESS);
  // max为标量
  RUN_ClipByValue_TEST(gert::SymbolShape({s3, s4}), gert::SymbolShape({}), gert::SymbolShape({}),
                       gert::SymbolShape({s3, s4}), ge::GRAPH_SUCCESS);
  // max广播至{s2,s3}
  RUN_ClipByValue_TEST(gert::SymbolShape({s2, s3}), gert::SymbolShape({}), gert::SymbolShape({s3}),
                       gert::SymbolShape({s2, s3}), ge::GRAPH_SUCCESS);
  // 广播至{s2,s3}
  RUN_ClipByValue_TEST(gert::SymbolShape({s2, s3}), gert::SymbolShape({s2, kOne}), gert::SymbolShape({s3}),
                       gert::SymbolShape({s2, s3}), ge::GRAPH_SUCCESS);
  // 全标量
  RUN_ClipByValue_TEST(gert::SymbolShape({}), gert::SymbolShape({}), gert::SymbolShape({}), gert::SymbolShape({}),
                       ge::GRAPH_SUCCESS);
  // 拓展维度
  RUN_ClipByValue_TEST(gert::SymbolShape({k5, kOne, k3}), gert::SymbolShape({k5, k3}), gert::SymbolShape({kOne, k3}),
                       gert::SymbolShape({k5, k5, k3}), ge::GRAPH_SUCCESS);
  // 不同维度广播至同一目标形状
  RUN_ClipByValue_TEST(gert::SymbolShape({s2, s3, s4}), gert::SymbolShape({s2, kOne, kOne}),
                       gert::SymbolShape({kOne, s3, s4}), gert::SymbolShape({s2, s3, s4}), ge::GRAPH_SUCCESS);
  // 异常用例
  RUN_ClipByValue_TEST(gert::SymbolShape({k3, k4}), gert::SymbolShape({k5, k5}), gert::SymbolShape({}),
                       gert::SymbolShape({k3, k4}), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAddN_1) {
  auto func = GetInferFunc("AddN");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("AddN", "addN");

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("N");
  AttrUtils::SetInt(op_desc, "N", 3);
  op_desc->AddDynamicInputDesc("x", 3, true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(5), Symbol(2), Symbol(3), Symbol(4)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), Symbol(2), Symbol(1), Symbol(1)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), Symbol(3), Symbol(1)}))
                           .OutputNum(1)
                           .Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto output_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(output_shape->GetDimNum(), 4);
  ASSERT_EQ(output_shape->GetDim(0), Symbol(5));
  ASSERT_EQ(output_shape->GetDim(1), Symbol(2));
  ASSERT_EQ(output_shape->GetDim(2), Symbol(3));
  ASSERT_EQ(output_shape->GetDim(3), Symbol(4));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAddN_2) {
  auto func = GetInferFunc("AddN");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("AddN", "addN");

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("n1");
  AttrUtils::SetInt(op_desc, "n1", 3);
  op_desc->AddDynamicInputDesc("x", 3, true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), Symbol(3)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), Symbol(3)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), Symbol(3)}))
                           .OutputNum(1)
                           .Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  auto output_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(output_shape->GetDimNum(), 2);
  ASSERT_EQ(output_shape->GetDim(0), Symbol(2));
  ASSERT_EQ(output_shape->GetDim(1), Symbol(3));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBiasAddGrad) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  InferSymbolShapeContextTestBuilder builder("BiasAddGrad", "BiasAddGrad");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("data_format");
  AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  auto func = GetInferFunc("BiasAddGrad");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s2}));

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("data_format");
  AttrUtils::SetStr(op_desc, "data_format", "TEST");
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("data_format");
  AttrUtils::SetStr(op_desc, "data_format", "NCHW");
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBroadcastTo) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto input_shape = gert::SymbolShape({s1});
  InferSymbolShapeContextTestBuilder builder("BroadcastTo", "BroadcastTo");
  std::vector<ge::Expression> symbol_value = {s0, s1};
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor({s0}, true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  auto func = GetInferFunc("BroadcastTo");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)), symbol_value);

  // 异常场景1 shape小于input_shape
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1});
  symbol_value = {s1};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor({Symbol(1)}, true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);

  // 异常场景2 input_shape无法广播到shape
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1});
  symbol_value = {s1, s0};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor({s0}, true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);

  // shape_value中包含-1
  builder.Destroy();
  input_shape = gert::SymbolShape({s0, s1});
  symbol_value = {Symbol(-1), Symbol(-1), s1};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor({Symbol(2)}, true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDim(0), Symbol(1));
  ASSERT_EQ(out_shape->GetDim(1), s0);
  ASSERT_EQ(out_shape->GetDim(2), s1);
}

// BroadcastTo 的 -1 维度来自值符号化符号（非常量、hint=-1）时，常量级 StaticCheckEq 识别不到，
// 会落入广播兼容检查被误判硬报错；需按 hint 识别并登记 Eq(dim, -1) guard 固化假设
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBroadcastToMinusOneHintGuardRegistered) {
  auto func = GetInferFunc("BroadcastTo");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto minus_one = shape_env.CreateSymbol(-1, MakeShared<InputShapeSource>(1, 0));

  InferSymbolShapeContextTestBuilder builder("BroadcastTo", "broadcast_to_minus_one_hint_guard");
  auto input_shape = gert::SymbolShape({s0, s1});
  std::vector<ge::Expression> symbol_value = {minus_one, minus_one, s1};
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor({Symbol(2)}, true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDim(0), Symbol(1));
  ASSERT_EQ(out_shape->GetDim(1), s0);
  ASSERT_EQ(out_shape->GetDim(2), s1);
  bool has_minus_one_guard = false;
  const auto guards = shape_env.GetAllSymbolCheckInfos();
  for (const auto &guard : guards) {
    const std::string guard_str(guard.expr.Str().get());
    if (guard_str.find(minus_one.Str().get()) != std::string::npos) {
      has_minus_one_guard = true;
    }
  }
  EXPECT_TRUE(has_minus_one_guard);
}

TEST_F(SymbolicShapeInferFuncUT, StridedSliceOutOfRangeNewAxisAndShrinkMaskIgnored) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const Symbol s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  const Symbol s1 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 1));
  const Symbol s2 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const Expression c0 = Symbol(0);
  const Expression c1 = Symbol(1);
  const Expression c2 = Symbol(2);
  const Expression c5 = Symbol(5);

  // 1. Out-of-range new_axis_mask=4 with spec length 2 and input rank 3 must not loop or insert dim 1.
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "strided_slice_oob_new_axis");
  BuildStridedSliceInferContext(builder, {s0, s1, s2}, {c0, c1}, {c2, c5}, {c1, c1}, 0, 0, 0, 4, 0);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  const gert::SymbolShape *out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_NE(out_shape, nullptr);
  ASSERT_EQ(out_shape->GetDimNum(), 3U);
  EXPECT_EQ(out_shape->GetDim(0), c2);
  EXPECT_EQ(out_shape->GetDim(1), Symbol(4));
  EXPECT_EQ(out_shape->GetDim(2), s2);

  // 2. With ellipsis_mask=1, out-of-range new_axis_mask=4 must not inflate ellipsis_mask_range.
  builder.Destroy();
  BuildStridedSliceInferContext(builder, {s0, s1, s2}, {c0, c1}, {c2, c5}, {c1, c1}, 0, 0, 1, 4, 0);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_NE(out_shape, nullptr);
  ASSERT_EQ(out_shape->GetDimNum(), 3U);
  EXPECT_EQ(out_shape->GetDim(0), s0);
  EXPECT_EQ(out_shape->GetDim(1), s1);
  EXPECT_EQ(out_shape->GetDim(2), Symbol(4));

  // 3. Out-of-range shrink_axis_mask=4 must not shrink axis 2.
  builder.Destroy();
  BuildStridedSliceInferContext(builder, {s0, s1, s2}, {c0, c1}, {c2, c5}, {c1, c1}, 0, 0, 0, 0, 4);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_NE(out_shape, nullptr);
  ASSERT_EQ(out_shape->GetDimNum(), 3U);
  EXPECT_EQ(out_shape->GetDim(0), c2);
  EXPECT_EQ(out_shape->GetDim(1), Symbol(4));
  EXPECT_EQ(out_shape->GetDim(2), s2);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBroadcastToStaticOneAndPassthroughEmitNoGuard) {
  auto func = GetInferFunc("BroadcastTo");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const Symbol s0 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 0));
  const Symbol s1 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(1, 0));

  InferSymbolShapeContextTestBuilder builder("BroadcastTo", "broadcast_to_static_one_and_passthrough");
  const gert::SymbolShape input_shape({kSymbolOne, s0});
  std::vector<ge::Expression> symbol_value = {s1, Symbol(-1)};
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor({Symbol(2)}, true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const gert::SymbolShape *out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_NE(out_shape, nullptr);
  EXPECT_EQ(out_shape->GetDim(0), s1);
  EXPECT_EQ(out_shape->GetDim(1), s0);
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConfusionSoftmaxGrad) {
  TestForBroadCast("ConfusionSoftmaxGrad", "ConfusionSoftmaxGrad");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLayerNormBetaGammaBackpropV2) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
  auto kone = ge::Symbol(1);
  auto ktwo = ge::Symbol(2);
  auto dy_shape = gert::SymbolShape({s0, s1, s2});
  auto res_for_gamma_shape = gert::SymbolShape({s0, s1, s2});
  InferSymbolShapeContextTestBuilder builder("LayerNormBetaGammaBackpropV2", "LayerNormBetaGammaBackpropV2");

  vector<int64_t> gamma_shape = {-1, 0, -1};
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("gamma_shape");
  AttrUtils::SetListInt(op_desc, "gamma_shape", gamma_shape);
  auto infer_context =
      builder.AppendInputSymbolTensor(dy_shape).AppendInputSymbolTensor(res_for_gamma_shape).OutputNum(2).Build();

  auto func = GetInferFunc("LayerNormBetaGammaBackpropV2");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({kone, s1, kone}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({kone, s1, kone}));

  builder.Destroy();
  gamma_shape = {2};
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("gamma_shape");
  AttrUtils::SetListInt(op_desc, "gamma_shape", gamma_shape);
  infer_context =
      builder.AppendInputSymbolTensor(dy_shape).AppendInputSymbolTensor(res_for_gamma_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({ktwo}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({ktwo}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLayerNormV3) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
  auto kone = ge::Symbol(1);
  auto x_shape = gert::SymbolShape({s0, s1, s2});
  auto gamma_shape = gert::SymbolShape({s0, s1, s2});
  auto beta_shape = gert::SymbolShape({s0, s1, s2});
  InferSymbolShapeContextTestBuilder builder("LayerNormV3", "LayerNormV3");

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("begin_norm_axis");
  AttrUtils::SetInt(op_desc, "begin_norm_axis", 2);
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gamma_shape)
                           .AppendInputSymbolTensor(beta_shape)
                           .OutputNum(3)
                           .Build();

  auto func = GetInferFunc("LayerNormV3");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({s0, s1, kone}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), gert::SymbolShape({s0, s1, kone}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLayerNormXBackpropV3) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto input_shape0 = gert::SymbolShape({s0, s1});
  auto input_shape1 = gert::SymbolShape({s0, s1});
  auto input_shape2 = gert::SymbolShape({s0, s1});
  auto input_shape3 = gert::SymbolShape({s0, s1});
  auto input_shape4 = gert::SymbolShape({s0, s1});
  InferSymbolShapeContextTestBuilder builder("LayerNormXBackpropV3", "LayerNormXBackpropV3");
  auto infer_context = builder.AppendInputSymbolTensor(input_shape0)
                           .AppendInputSymbolTensor(input_shape1)
                           .AppendInputSymbolTensor(input_shape2)
                           .AppendInputSymbolTensor(input_shape3)
                           .AppendInputSymbolTensor(input_shape4)
                           .OutputNum(2)
                           .Build();
  auto func = GetInferFunc("LayerNormXBackpropV3");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), input_shape1);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLayerNormXBackpropV2) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto input_shape0 = gert::SymbolShape({s0, s1});
  auto input_shape1 = gert::SymbolShape({s0, s1});
  auto input_shape2 = gert::SymbolShape({s0, s1});
  auto input_shape3 = gert::SymbolShape({s0, s1});
  auto input_shape4 = gert::SymbolShape({s0, s1});
  InferSymbolShapeContextTestBuilder builder("LayerNormXBackpropV2", "LayerNormXBackpropV2");
  auto infer_context = builder.AppendInputSymbolTensor(input_shape0)
                           .AppendInputSymbolTensor(input_shape1)
                           .AppendInputSymbolTensor(input_shape2)
                           .AppendInputSymbolTensor(input_shape3)
                           .AppendInputSymbolTensor(input_shape4)
                           .OutputNum(2)
                           .Build();
  auto func = GetInferFunc("LayerNormXBackpropV2");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), input_shape1);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLayerNormV4) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
  auto kone = ge::Symbol(1);
  auto x_shape = gert::SymbolShape({s0, s1, s2});
  InferSymbolShapeContextTestBuilder builder("LayerNormV4", "LayerNormV4");

  // 正常场景：归一化最后2个维度
  // x_shape={s0, s1, s2} norm_shape shape={2}
  // 期望Y_shape={s0, s1, s2}, Mean_shape={s0, 1, 1}, Rstd_shape={s0, 1, 1}
  auto op_desc = builder.GetOrCreateOpDescPtr();
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({ge::Symbol(2)}))
                           .OutputNum(3)
                           .Build();

  auto func = GetInferFunc("LayerNormV4");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape1 = gert::SymbolShape({s0, s1, s2});
  auto expect_shape2 = gert::SymbolShape({s0, kone, kone});
  auto expect_shape3 = gert::SymbolShape({s0, kone, kone});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape2);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), expect_shape3);

  // 正常场景2：norm_shape为scalar，norm_shape_len=1
  // x_shape={s0, s1, s2} norm_shape shape={}
  // 期望Y_shape={s0, s1, s2}, Mean_shape={s0, s1, 1}, Rstd_shape={s0, s1, 1}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  infer_context =
      builder.AppendInputSymbolTensor(x_shape).AppendInputSymbolTensor(gert::SymbolShape()).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape2 = gert::SymbolShape({s0, s1, kone});
  expect_shape3 = gert::SymbolShape({s0, s1, kone});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape2);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), expect_shape3);

  // 异常场景1：norm_shape的维度数 > 1
  // x_shape={s0, s1, s2} norm_shape shape={2, 3}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  infer_context = builder.AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape({ge::Symbol(2), ge::Symbol(3)}))
                      .OutputNum(3)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景2：norm_shape的长度超过输入X的维度
  // x_shape={s0, s1, s2} norm_shape shape={4} (长度为4，超过x_shape的维度3)
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  infer_context = builder.AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape({ge::Symbol(4)}))
                      .OutputNum(3)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2DBackpropInputD) {
  auto func = GetInferFunc("Conv2DBackpropInputD");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 4));
  InferSymbolShapeContextTestBuilder builder("Conv2DBackpropInputD", "conv2DBackpropInputD");
  // 1. 异常场景1：Attr input原始形状输入维度不为4
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("input_size");
  std::vector<int64_t> input_list0 = {1, 2, 3};
  AttrUtils::SetListInt(op_desc, "input_size", input_list0);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s2}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 2. 正常场景1
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("input_size");
  std::vector<int64_t> input_list1 = {1, 2, 3, 4};
  AttrUtils::SetListInt(op_desc, "input_size", input_list1);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2, s3}))
                      .AppendInputSymbolTensor(gert::SymbolShape({s2}))
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), input_list1.size());
  // dim1
  ASSERT_EQ(out_shape->GetDim(0), Symbol(input_list1[0]));
  // dim2
  ASSERT_EQ(out_shape->GetDim(1), Symbol(input_list1[1]));
  // dim3
  ASSERT_EQ(out_shape->GetDim(2), Symbol(input_list1[2]));
  // dim4
  ASSERT_EQ(out_shape->GetDim(3), Symbol(input_list1[3]));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2DBackpropFilterD) {
  auto func = GetInferFunc("Conv2DBackpropFilterD");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 4));
  InferSymbolShapeContextTestBuilder builder("Conv2DBackpropFilterD", "conv2DBackpropFilterD");
  // 1. 异常场景1：Attr input原始形状输入维度不为4
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("input_size");
  std::vector<int64_t> input_list0 = {1, 2, 3};
  AttrUtils::SetListInt(op_desc, "input_size", input_list0);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s2}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  // 2. 正常场景1
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("input_size");
  std::vector<int64_t> input_list1 = {1, 2, 3, 4};
  AttrUtils::SetListInt(op_desc, "input_size", input_list1);
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2, s3}))
                      .AppendInputSymbolTensor(gert::SymbolShape({s2}))
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), input_list1.size());
  // dim1
  ASSERT_EQ(out_shape->GetDim(0), Symbol(input_list1[0]));
  // dim2
  ASSERT_EQ(out_shape->GetDim(1), Symbol(input_list1[1]));
  // dim3
  ASSERT_EQ(out_shape->GetDim(2), Symbol(input_list1[2]));
  // dim4
  ASSERT_EQ(out_shape->GetDim(3), Symbol(input_list1[3]));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSquareSumV1) {
  auto func = GetInferFunc("SquareSumV1");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
  auto x_shape = gert::SymbolShape({s0, s1, s2});
  InferSymbolShapeContextTestBuilder builder("SquareSumV1", "SquareSumV1");

  // 1. 异常场景1：Attr axis参数非法
  auto op_desc = builder.GetOrCreateOpDescPtr();
  std::vector<int64_t> axis0 = {0, 3};
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", axis0);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", true);
  auto infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 2. 正常场景1 keep_dims true
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  std::vector<int64_t> axis1 = {0, 1};
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", axis1);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", true);
  infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), x_shape.GetDimNum());
  // dim0
  ASSERT_EQ(out_shape->GetDim(0), Symbol(1));
  // dim1
  ASSERT_EQ(out_shape->GetDim(1), Symbol(1));
  // dim2
  ASSERT_EQ(out_shape->GetDim(2), x_shape.GetDim(2));

  // 3. 正常场景2 keep_dims false
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  std::vector<int64_t> axis2 = {0, 1};
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetListInt(op_desc, "axis", axis2);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", false);
  infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), 1);
  // dim0
  ASSERT_EQ(out_shape->GetDim(0), x_shape.GetDim(2));
}

static void BuildConv2DInferContext(InferSymbolShapeContextTestBuilder &builder,
                                    const std::initializer_list<Expression> &x_values,
                                    const std::initializer_list<Expression> &w_values,
                                    const std::vector<int64_t> &strides_values, const std::vector<int64_t> &pads_values,
                                    const std::vector<int64_t> &dilations_values, int64_t groups = 1,
                                    Format x_format = FORMAT_NCHW, Format w_format = FORMAT_NCHW,
                                    size_t output_num = 1) {
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("strides");
  op_desc->AppendIrAttrName("pads");
  op_desc->AppendIrAttrName("dilations");
  op_desc->AppendIrAttrName("groups");
  AttrUtils::SetListInt(op_desc, "strides", strides_values);
  AttrUtils::SetListInt(op_desc, "pads", pads_values);
  AttrUtils::SetListInt(op_desc, "dilations", dilations_values);
  AttrUtils::SetInt(op_desc, "groups", groups);
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), x_format, DT_FLOAT));
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), w_format, DT_FLOAT));
  builder
      .AppendInputSymbolTensor(gert::SymbolShape(x_values))  // input_x
      .AppendInputSymbolTensor(gert::SymbolShape(w_values))  // w
      .OutputNum(output_num);
  op_desc->MutableInputDesc(0)->SetOriginFormat(x_format);
  op_desc->MutableInputDesc(1)->SetOriginFormat(w_format);
  // 默认让输出 origin format 与 x 相同，已有用例的维序断言保持不变。
  // 交叉 format 的用例在 Build 之前改写输出 desc。
  for (size_t i = 0U; i < output_num; ++i) {
    GeTensorDesc y_desc(GeShape(), x_format, DT_FLOAT);
    y_desc.SetOriginFormat(x_format);
    y_desc.SetFormat(x_format);
    op_desc->AddOutputDesc(y_desc);
  }
}

static void SetConv2DV2ExtraAttrs(const ge::OpDescPtr &op_desc, const std::string &pad_mode) {
  op_desc->AppendIrAttrName("data_format");
  op_desc->AppendIrAttrName("offset_x");
  op_desc->AppendIrAttrName("pad_mode");
  op_desc->AppendIrAttrName("enable_hf32");
  AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  AttrUtils::SetInt(op_desc, "offset_x", 0);
  AttrUtils::SetStr(op_desc, "pad_mode", pad_mode);
  AttrUtils::SetBool(op_desc, "enable_hf32", false);
}

static void SetExtendConv2DExtraAttrs(const ge::OpDescPtr &op_desc, const std::string &pad_mode) {
  op_desc->AppendIrAttrName("data_format");
  op_desc->AppendIrAttrName("offset_x");
  op_desc->AppendIrAttrName("round_mode");
  op_desc->AppendIrAttrName("pad_mode");
  op_desc->AppendIrAttrName("enable_hf32");
  AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  AttrUtils::SetInt(op_desc, "offset_x", 0);
  AttrUtils::SetStr(op_desc, "round_mode", "rint");
  AttrUtils::SetStr(op_desc, "pad_mode", pad_mode);
  AttrUtils::SetBool(op_desc, "enable_hf32", false);
}

static gert::InferSymbolContext *BuildExtendConv2DInferContext(
    InferSymbolShapeContextTestBuilder &builder, const std::initializer_list<Expression> &x_values,
    const std::initializer_list<Expression> &w_values, const std::vector<int64_t> &strides,
    const std::vector<int64_t> &pads, const std::vector<int64_t> &dilations, const std::string &pad_mode,
    size_t output_num = 1, Format y_format = FORMAT_NHWC, Format y1_format = FORMAT_NHWC) {
  builder.Destroy();
  BuildConv2DInferContext(builder, x_values, w_values, strides, pads, dilations, 1, FORMAT_NHWC, FORMAT_HWCN,
                          output_num);
  auto op_desc = builder.GetOrCreateOpDescPtr();
  SetExtendConv2DExtraAttrs(op_desc, pad_mode);
  op_desc->MutableOutputDesc(0)->SetOriginFormat(y_format);
  op_desc->MutableOutputDesc(0)->SetFormat(y_format);
  if (output_num > 1U) {
    op_desc->MutableOutputDesc(1)->SetOriginFormat(y1_format);
    op_desc->MutableOutputDesc(1)->SetFormat(y1_format);
  }
  return builder.Build();
}

static gert::InferSymbolContext *BuildConv2DV2InferContext(
    InferSymbolShapeContextTestBuilder &builder, const std::initializer_list<Expression> &x_values,
    const std::initializer_list<Expression> &w_values, const std::vector<int64_t> &strides,
    const std::vector<int64_t> &pads, const std::vector<int64_t> &dilations, const std::string &pad_mode) {
  builder.Destroy();
  BuildConv2DInferContext(builder, x_values, w_values, strides, pads, dilations, 1, FORMAT_NHWC, FORMAT_HWCN);
  SetConv2DV2ExtraAttrs(builder.GetOrCreateOpDescPtr(), pad_mode);
  return builder.Build();
}

static void CheckConv2DV2SpecificOutput(gert::InferSymbolContext *infer_context, const Expression &s0,
                                        const Expression &s1, const Expression &s2, const Expression &s4,
                                        const Expression &s5, const Expression &s7) {
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDimNum(), 4U);
  ASSERT_EQ(out_shape->GetDim(0), s0);
  ASSERT_EQ(out_shape->GetDim(1), sym::Floor(s1 - (s4 - Symbol(1))));
  ASSERT_EQ(out_shape->GetDim(2), sym::Floor(s2 - (s5 - Symbol(1))));
  ASSERT_EQ(out_shape->GetDim(3), s7);
}

static void BuildEinsumInferContext(InferSymbolShapeContextTestBuilder &builder,
                                    const std::vector<gert::SymbolShape> &input_shapes, const std::string &equation,
                                    int64_t n_value = -1) {
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("equation");
  op_desc->AppendIrAttrName("N");
  AttrUtils::SetStr(op_desc, "equation", equation);
  AttrUtils::SetInt(op_desc, "N", n_value < 0 ? static_cast<int64_t>(input_shapes.size()) : n_value);
  op_desc->AddDynamicInputDesc("x", input_shapes.size(), true);
  for (const auto &shape : input_shapes) {
    builder.AppendInputSymbolTensor(shape);
  }
  builder.OutputNum(1);
}

static void RunInferSymbolicShapeForEinsumSuccessCases() {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));

  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "ab,bc->ac");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDimNum(), 2U);
  ASSERT_EQ(out_shape->GetDim(0), s0);
  ASSERT_EQ(out_shape->GetDim(1), s2);

  builder.Destroy();
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1, s2}), gert::SymbolShape({s0, s2, s3})},
                          "...ab,...bc->...ac");
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDimNum(), 3U);
  ASSERT_EQ(out_shape->GetDim(0), s0);
  ASSERT_EQ(out_shape->GetDim(1), s1);
  ASSERT_EQ(out_shape->GetDim(2), s3);
}

static void RunInferSymbolicShapeForEinsumInvalidCases() {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));

  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "ab,bc->ad");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  builder.Destroy();
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1, s2}), gert::SymbolShape({s0, s2, s3})},
                          "...ab,...bc->ac");
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  builder.Destroy();
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s4, s2})}, "ab,bc->ac");
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  builder.Destroy();
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, Symbol(1)}), gert::SymbolShape({s4, s2})}, "ab,bc->ac");
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  builder.Destroy();
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "ab,bc->ac", 1);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

static void RunInferSymbolicShapeForEinsum() {
  RunInferSymbolicShapeForEinsumSuccessCases();
  RunInferSymbolicShapeForEinsumInvalidCases();
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum) {
  RunInferSymbolicShapeForEinsum();
}

static void AppendConv2DPaddingAttrs(const ge::OpDescPtr &op_desc, const std::string &padding) {
  op_desc->AppendIrAttrName("data_format");
  op_desc->AppendIrAttrName("offset_x");
  op_desc->AppendIrAttrName("padding");
  AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  AttrUtils::SetInt(op_desc, "offset_x", 0);
  AttrUtils::SetStr(op_desc, "padding", padding);
}

static void RunConv2DInvalidFormatCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_ND,
                          FORMAT_NHWC);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), PARAM_INVALID);
  builder.Destroy();
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_ND);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

static void RunConv2DInvalidGroupsCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(15, MakeShared<InputShapeSource>(0, 7));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 2, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

static void RunConv2DInvalidAttrVectorCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 7));
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  std::vector<int64_t> strides = {1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 2, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  builder.Destroy();
  strides = {0, 0, 0, 0};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 2, FORMAT_NHWC,
                          FORMAT_HWCN);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  builder.Destroy();
  strides = {1, 1, 1, 1};
  dilations = {1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 2, FORMAT_NHWC,
                          FORMAT_HWCN);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

static void RunConv2DInvalidFormatAndAttrCase() {
  RunConv2DInvalidFormatCase();
  RunConv2DInvalidGroupsCase();
  RunConv2DInvalidAttrVectorCase();
}

static void RunConv2DZeroTensorCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(0, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 7));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDim(0), s0);
  ASSERT_EQ(out_shape->GetDim(3), s7);
}

static void RunConv2DBasicFormatCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 7));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  builder.Destroy();
  BuildConv2DInferContext(builder, {s0, s3, s1, s2}, {s7, s6, s4, s5}, strides, pads, dilations, 1, FORMAT_NCHW,
                          FORMAT_NCHW);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

static void RunConv2DWithEmptyPaddingAttrCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 7));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 2, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto op_desc = builder.GetOrCreateOpDescPtr();
  AppendConv2DPaddingAttrs(op_desc, "");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

static void RunConv2DZeroAndStandardCase() {
  RunConv2DZeroTensorCase();
  RunConv2DBasicFormatCase();
  RunConv2DWithEmptyPaddingAttrCase();
}

static void RunConv2DExplicitPaddingCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(32, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(32, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {2, 2, 2, 2};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  AppendConv2DPaddingAttrs(builder.GetOrCreateOpDescPtr(), "EXPLICIT");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

static void RunConv2DDilationPaddingCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 2, 2, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

static void RunConv2DInvalidOutputSizeCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

static void RunConv2DPadOffsetCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {1, 0, 1, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

static void RunConv2DSamePaddingCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(48, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 2, 2, 1};
  std::vector<int64_t> pads = {-1, -1, -1, -1};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  AppendConv2DPaddingAttrs(builder.GetOrCreateOpDescPtr(), "SAME");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

static void RunConv2DValidPaddingCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(48, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 2, 2, 1};
  std::vector<int64_t> pads = {-1, -1, -1, -1};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  AppendConv2DPaddingAttrs(builder.GetOrCreateOpDescPtr(), "VALID");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

static void RunConv2DInvalidPaddingModeCase() {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(48, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 2, 2, 1};
  std::vector<int64_t> pads = {-1, -1, -1, -1};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  AppendConv2DPaddingAttrs(builder.GetOrCreateOpDescPtr(), "AABB");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

static void RunConv2DPaddingRelatedCase() {
  RunConv2DExplicitPaddingCase();
  RunConv2DDilationPaddingCase();
  RunConv2DInvalidOutputSizeCase();
  RunConv2DPadOffsetCase();
  RunConv2DSamePaddingCase();
  RunConv2DValidPaddingCase();
  RunConv2DInvalidPaddingModeCase();
}

static void RunInferSymbolicShapeForConv2D() {
  RunConv2DInvalidFormatAndAttrCase();
  RunConv2DZeroAndStandardCase();
  RunConv2DPaddingRelatedCase();
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D) {
  RunInferSymbolicShapeForConv2D();
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2DV2) {
  auto func = GetInferFunc("Conv2DV2");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2DV2", "conv2DV2");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};

  auto infer_context =
      BuildConv2DV2InferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "SPECIFIC");
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  CheckConv2DV2SpecificOutput(infer_context, s0, s1, s2, s4, s5, s7);

  infer_context =
      BuildConv2DV2InferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "SAME_LOWER");
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  infer_context =
      BuildConv2DV2InferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "AABB");
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  builder.Destroy();
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForExtendConv2D) {
  auto func = GetInferFunc("ExtendConv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("ExtendConv2D", "extendConv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};

  auto infer_context =
      BuildExtendConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "SPECIFIC");
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  CheckConv2DV2SpecificOutput(infer_context, s0, s1, s2, s4, s5, s7);

  infer_context = BuildExtendConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations,
                                                "SAME_LOWER");
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  infer_context =
      BuildExtendConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "AABB");
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
  builder.Destroy();
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForExtendConv2DY1FeedsNextX) {
  auto func = GetInferFunc("ExtendConv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder first_builder("ExtendConv2D", "extendConv2D0");
  InferSymbolShapeContextTestBuilder second_builder("ExtendConv2D", "extendConv2D1");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  auto s8 = shape_env.CreateSymbol(32, MakeShared<InputShapeSource>(1, 8));
  const auto one = Symbol(1);
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};

  auto first_context = BuildExtendConv2DInferContext(first_builder, {s0, s1, s2, s3}, {one, one, s3, s7}, strides, pads,
                                                     dilations, "SPECIFIC", 2);
  ASSERT_EQ(func(first_context), ge::GRAPH_SUCCESS);
  auto y_shape = first_context->GetOutputSymbolShape(0);
  auto y1_shape = first_context->GetOutputSymbolShape(1);
  ASSERT_NE(y_shape, nullptr);
  ASSERT_NE(y1_shape, nullptr);
  ASSERT_EQ(y1_shape->GetDimNum(), 4U);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*y1_shape), SymbolicInferUtil::GetSymbolDims(*y_shape));
  ASSERT_EQ(y1_shape->GetDim(0), s0);
  ASSERT_EQ(y1_shape->GetDim(3), s7);

  auto second_context = BuildExtendConv2DInferContext(
      second_builder, {y1_shape->GetDim(0), y1_shape->GetDim(1), y1_shape->GetDim(2), y1_shape->GetDim(3)},
      {one, one, s7, s8}, strides, pads, dilations, "SPECIFIC", 2);
  ASSERT_EQ(func(second_context), ge::GRAPH_SUCCESS);
  auto next_x_shape = second_context->GetInputSymbolShape(0);
  ASSERT_NE(next_x_shape, nullptr);
  ASSERT_EQ(next_x_shape->GetDimNum(), 4U);
  auto next_y_shape = second_context->GetOutputSymbolShape(0);
  auto next_y1_shape = second_context->GetOutputSymbolShape(1);
  ASSERT_NE(next_y_shape, nullptr);
  ASSERT_NE(next_y1_shape, nullptr);
  ASSERT_EQ(next_y_shape->GetDimNum(), 4U);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*next_y1_shape), SymbolicInferUtil::GetSymbolDims(*next_y_shape));
  ASSERT_EQ(next_y_shape->GetDim(0), s0);
  ASSERT_EQ(next_y_shape->GetDim(3), s8);
  first_builder.Destroy();
  second_builder.Destroy();
}

struct ConvLayoutSymbols {
  Expression n;
  Expression h;
  Expression w;
  Expression cin;
  Expression kh;
  Expression kw;
  Expression cout;
};

static ConvLayoutSymbols MakeConvLayoutSymbols(ShapeEnvAttr &shape_env) {
  ConvLayoutSymbols symbols;
  symbols.n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  symbols.h = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 1));
  symbols.w = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  symbols.cin = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 3));
  symbols.kh = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(1, 0));
  symbols.kw = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(1, 1));
  symbols.cout = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(1, 3));
  return symbols;
}

static Expression ConvOutSpatial(const Expression &input, const Expression &kernel) {
  return sym::Floor(input - (kernel - Symbol(1)));
}

static void SetOutputOriginFormats(const OpDescPtr &op_desc, const std::initializer_list<Format> formats) {
  ASSERT_NE(op_desc, nullptr);
  size_t index = 0U;
  for (const auto format : formats) {
    auto desc = op_desc->MutableOutputDesc(static_cast<uint32_t>(index));
    ASSERT_NE(desc, nullptr);
    desc->SetOriginFormat(format);
    desc->SetFormat(format);
    ++index;
  }
}

static void ExpectSymbolDims(const gert::SymbolShape *shape, const std::vector<Expression> &expected) {
  ASSERT_NE(shape, nullptr);
  ASSERT_EQ(shape->GetDimNum(), expected.size());
  for (size_t i = 0U; i < expected.size(); ++i) {
    EXPECT_EQ(shape->GetDim(i), expected[i]);
  }
}

// x 是 NHWC，y 的 origin format 是 NCHW，符号维必须按 y 排成 [N, Cout, H, W]。
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_NhwcInputNchwOutput) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto symbols = MakeConvLayoutSymbols(shape_env);
  const std::vector<int64_t> ones = {1, 1, 1, 1};
  const std::vector<int64_t> pads = {0, 0, 0, 0};
  BuildConv2DInferContext(builder, {symbols.n, symbols.h, symbols.w, symbols.cin},
                          {symbols.kh, symbols.kw, symbols.cin, symbols.cout}, ones, pads, ones, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  SetOutputOriginFormats(builder.GetOrCreateOpDescPtr(), {FORMAT_NCHW});
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ExpectSymbolDims(
      infer_context->GetOutputSymbolShape(0),
      {symbols.n, symbols.cout, ConvOutSpatial(symbols.h, symbols.kh), ConvOutSpatial(symbols.w, symbols.kw)});
}

// x 是 NCHW，y 的 origin format 是 NHWC，符号维按 y 排成 [N, H, W, Cout]。
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_NchwInputNhwcOutput) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto symbols = MakeConvLayoutSymbols(shape_env);
  const std::vector<int64_t> ones = {1, 1, 1, 1};
  const std::vector<int64_t> pads = {0, 0, 0, 0};
  BuildConv2DInferContext(builder, {symbols.n, symbols.cin, symbols.h, symbols.w},
                          {symbols.cout, symbols.cin, symbols.kh, symbols.kw}, ones, pads, ones, 1, FORMAT_NCHW,
                          FORMAT_NCHW);
  SetOutputOriginFormats(builder.GetOrCreateOpDescPtr(), {FORMAT_NHWC});
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ExpectSymbolDims(infer_context->GetOutputSymbolShape(0), {symbols.n, ConvOutSpatial(symbols.h, symbols.kh),
                                                            ConvOutSpatial(symbols.w, symbols.kw), symbols.cout});
}

// x 与 y 的 format 相同时，维序与修改前一致。
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_OutputFormatSameAsInput) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto symbols = MakeConvLayoutSymbols(shape_env);
  const std::vector<int64_t> ones = {1, 1, 1, 1};
  const std::vector<int64_t> pads = {0, 0, 0, 0};
  const auto oh = ConvOutSpatial(symbols.h, symbols.kh);
  const auto ow = ConvOutSpatial(symbols.w, symbols.kw);

  BuildConv2DInferContext(builder, {symbols.n, symbols.h, symbols.w, symbols.cin},
                          {symbols.kh, symbols.kw, symbols.cin, symbols.cout}, ones, pads, ones, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ExpectSymbolDims(infer_context->GetOutputSymbolShape(0), {symbols.n, oh, ow, symbols.cout});

  builder.Destroy();
  BuildConv2DInferContext(builder, {symbols.n, symbols.cin, symbols.h, symbols.w},
                          {symbols.cout, symbols.cin, symbols.kh, symbols.kw}, ones, pads, ones, 1, FORMAT_NCHW,
                          FORMAT_NCHW);
  infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ExpectSymbolDims(infer_context->GetOutputSymbolShape(0), {symbols.n, symbols.cout, oh, ow});
}

// y 与 y1 几何相同，维序各自跟随自己的 origin format。
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForExtendConv2D_YAndY1FormatsDiffer) {
  auto func = GetInferFunc("ExtendConv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("ExtendConv2D", "extendConv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto symbols = MakeConvLayoutSymbols(shape_env);
  const std::vector<int64_t> ones = {1, 1, 1, 1};
  const std::vector<int64_t> pads = {0, 0, 0, 0};
  const auto oh = ConvOutSpatial(symbols.h, symbols.kh);
  const auto ow = ConvOutSpatial(symbols.w, symbols.kw);
  auto infer_context = BuildExtendConv2DInferContext(builder, {symbols.n, symbols.h, symbols.w, symbols.cin},
                                                     {symbols.kh, symbols.kw, symbols.cin, symbols.cout}, ones, pads,
                                                     ones, "SPECIFIC", 2, FORMAT_NCHW, FORMAT_NHWC);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ExpectSymbolDims(infer_context->GetOutputSymbolShape(0), {symbols.n, symbols.cout, oh, ow});
  ExpectSymbolDims(infer_context->GetOutputSymbolShape(1), {symbols.n, oh, ow, symbols.cout});

  infer_context = BuildExtendConv2DInferContext(builder, {symbols.n, symbols.h, symbols.w, symbols.cin},
                                                {symbols.kh, symbols.kw, symbols.cin, symbols.cout}, ones, pads, ones,
                                                "SPECIFIC", 2, FORMAT_NCHW, FORMAT_NCHW);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ExpectSymbolDims(infer_context->GetOutputSymbolShape(0), {symbols.n, symbols.cout, oh, ow});
  ExpectSymbolDims(infer_context->GetOutputSymbolShape(1), {symbols.n, symbols.cout, oh, ow});
}

// 输出 origin format 不是 NCHW/NHWC 时，推导失败。
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_UnsupportedOutputFormat) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto symbols = MakeConvLayoutSymbols(shape_env);
  const std::vector<int64_t> ones = {1, 1, 1, 1};
  const std::vector<int64_t> pads = {0, 0, 0, 0};
  BuildConv2DInferContext(builder, {symbols.n, symbols.h, symbols.w, symbols.cin},
                          {symbols.kh, symbols.kw, symbols.cin, symbols.cout}, ones, pads, ones, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  SetOutputOriginFormats(builder.GetOrCreateOpDescPtr(), {FORMAT_HWCN});
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAddLayerNorm) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("AddLayerNorm", "addlayernorm");
  auto x1_shape = gert::SymbolShape({s0, s1, s2});
  auto x2_shape = gert::SymbolShape({s0, s1, s2});
  auto gamma_shape = gert::SymbolShape({s1, s2});
  auto beta_shape = gert::SymbolShape({s1, s2});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  auto infer_context = builder.AppendInputSymbolTensor(x1_shape)
                           .AppendInputSymbolTensor(x2_shape)
                           .AppendInputSymbolTensor(gamma_shape)
                           .AppendInputSymbolTensor(beta_shape)
                           .OutputNum(4)
                           .Build();

  const auto func = GetInferFunc("AddLayerNorm");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape1 = gert::SymbolShape({s0, s1, s2});
  auto expect_shape2 = gert::SymbolShape({s0, Symbol(1), Symbol(1)});
  auto expect_shape3 = gert::SymbolShape({s0, Symbol(1), Symbol(1)});
  auto expect_shape4 = gert::SymbolShape({s0, s1, s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape2);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), expect_shape3);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(3), expect_shape4);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForApplyAdagradD) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("ApplyAdagradD", "ApplyAdagradD");
  auto var_shape = gert::SymbolShape({s0, s1, s2});
  auto accum_shape = gert::SymbolShape({s0, s1, s2});
  auto lr_shape = gert::SymbolShape({s0, s1, s2});
  auto grad_shape = gert::SymbolShape({s0, s1, s2});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  auto infer_context = builder.AppendInputSymbolTensor(var_shape)
                           .AppendInputSymbolTensor(accum_shape)
                           .AppendInputSymbolTensor(lr_shape)
                           .AppendInputSymbolTensor(grad_shape)
                           .OutputNum(2)
                           .Build();

  const auto func = GetInferFunc("ApplyAdagradD");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape1 = gert::SymbolShape({s0, s1, s2});
  auto expect_shape2 = gert::SymbolShape({s0, s1, s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape2);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForApplyAdamD) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("ApplyAdamD", "ApplyAdamD");
  auto var_shape = gert::SymbolShape({s0, s1, s2});
  auto m_shape = gert::SymbolShape({s0, s1, s2});
  auto v_shape = gert::SymbolShape({s0, s1, s2});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  auto infer_context = builder.AppendInputSymbolTensor(var_shape)
                           .AppendInputSymbolTensor(m_shape)
                           .AppendInputSymbolTensor(v_shape)
                           .OutputNum(3)
                           .Build();

  const auto func = GetInferFunc("ApplyAdamD");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1, s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), expect_shape);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAssign) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("Assign", "Assign");
  auto ref_shape = gert::SymbolShape({s0, s1, s2});
  auto value_shape = gert::SymbolShape({s0, s1, s2});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  auto infer_context =
      builder.AppendInputSymbolTensor(ref_shape).AppendInputSymbolTensor(value_shape).OutputNum(1).Build();

  const auto func = GetInferFunc("Assign");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape1 = gert::SymbolShape({s0, s1, s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape1);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBNTrainingUpdate) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  InferSymbolShapeContextTestBuilder builder("BNTrainingUpdate", "BNTrainingUpdate");
  auto x_shape = gert::SymbolShape({s0, s1, s2});
  auto scale_shape = gert::SymbolShape({s0, s1});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(scale_shape)
                           .AppendInputSymbolTensor(scale_shape)
                           .AppendInputSymbolTensor(scale_shape)
                           .AppendInputSymbolTensor(scale_shape)
                           .OutputNum(5)
                           .Build();

  const auto func = GetInferFunc("BNTrainingUpdate");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape1 = gert::SymbolShape({s0, s1, s2});
  auto expect_shape2 = gert::SymbolShape({s0, s1});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape1);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape2);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), expect_shape2);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(3), expect_shape2);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(4), expect_shape2);
}

/**
 * 测试场景：BatchNormV3 五输入、五输出的符号 Shape 推导。
 * 测试输入：x 的符号 Shape 为 [N, C, H, W]，weight、bias、running_mean、running_var 的符号 Shape 均为 [C]。
 * 期望输出：y 的符号 Shape 为 [N, C, H, W]，其余四个输出的符号 Shape 均为 [C]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBatchNormV3) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto c = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto h = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto w = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto channel = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));

  InferSymbolShapeContextTestBuilder builder("BatchNormV3", "BatchNormV3");
  auto x_shape = gert::SymbolShape({n, c, h, w});
  auto parameter_shape = gert::SymbolShape({channel});
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .OutputNum(5)
                           .Build();

  const auto func = GetInferFunc("BatchNormV3");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  for (size_t i = 1U; i < 5U; ++i) {
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(i), parameter_shape);
  }
}

/**
 * 测试场景：BatchNorm 五输入、六输出的符号 Shape 推导，包含 mean 和 variance 可选输入实例化场景。
 * 测试输入：x 的符号 Shape 为 [N, C, H, W]，scale、offset、mean、variance 的符号 Shape 均为 [C]。
 * 期望输出：y 的符号 Shape 为 [N, C, H, W]，batch_mean、batch_variance、reserve_space_1、reserve_space_2 的符号 Shape
 * 均为 [C]，reserve_space_3 的符号 Shape 为 [1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBatchNorm) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto c = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto h = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto w = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto channel = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));

  InferSymbolShapeContextTestBuilder builder("BatchNorm", "BatchNorm");
  auto x_shape = gert::SymbolShape({n, c, h, w});
  auto parameter_shape = gert::SymbolShape({channel});
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .AppendInputSymbolTensor(parameter_shape)
                           .OutputNum(6)
                           .Build();

  const auto func = GetInferFunc("BatchNorm");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  for (size_t i = 1U; i < 5U; ++i) {
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(i), parameter_shape);
  }
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(5), gert::SymbolShape({Symbol(1)}));
}

TEST_F(SymbolicShapeInferFuncUT, BatchNormGuardsSymbolicChannelAgainstParameters) {
  const auto func = GetInferFunc("BatchNorm");
  ASSERT_NE(func, nullptr);
  for (const auto &format : {"NHWC", "NCHW", "NDHWC", "NCDHW"}) {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const bool channel_last = std::string(format) == "NHWC" || std::string(format) == "NDHWC";
    const bool rank_five = std::string(format) == "NDHWC" || std::string(format) == "NCDHW";
    std::vector<Expression> dims(rank_five ? 5U : 4U, Symbol(2));
    const auto channel_index = channel_last ? dims.size() - 1U : 1U;
    const auto channel = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, channel_index));
    dims[channel_index] = channel;
    gert::SymbolShape x_shape;
    for (const auto &dim : dims) {
      x_shape.AppendDim(dim);
    }
    const auto parameter_shape = gert::SymbolShape({Symbol(64)});
    InferSymbolShapeContextTestBuilder builder("BatchNorm", "BatchNorm");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("epsilon");
    op_desc->AppendIrAttrName("data_format");
    AttrUtils::SetFloat(op_desc, "epsilon", 0.001F);
    AttrUtils::SetStr(op_desc, "data_format", format);
    for (const auto &name : {"x", "scale", "offset"}) {
      op_desc->AppendIrInput(name, kIrInputRequired);
      op_desc->AddInputDesc(name, GeTensorDesc());
    }
    for (const auto &name : {"mean", "variance"}) {
      op_desc->AppendIrInput(name, kIrInputOptional);
      op_desc->AddInputDesc(name, GeTensorDesc());
    }
    auto context = builder.AppendInputSymbolTensor(x_shape)
                       .AppendInputSymbolTensor(parameter_shape)
                       .AppendInputSymbolTensor(parameter_shape)
                       .AppendInputSymbolTensor(parameter_shape)
                       .AppendInputSymbolTensor(parameter_shape)
                       .OutputNum(6)
                       .Build();
    ASSERT_EQ(func(context), GRAPH_SUCCESS) << format;
    EXPECT_EQ(SymbolicUtils::StaticCheckEq(channel, Symbol(64)), TriBool::kTrue) << format;
    const auto guards = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(guards.size(), 1U) << format;
    bool guard_result = false;
    ASSERT_TRUE(guards[0].expr.Subs({{channel, Symbol(64)}}).GetConstValue(guard_result)) << format;
    EXPECT_TRUE(guard_result) << format;
    ASSERT_TRUE(guards[0].expr.Subs({{channel, Symbol(63)}}).GetConstValue(guard_result)) << format;
    EXPECT_FALSE(guard_result) << format;
  }
}

TEST_F(SymbolicShapeInferFuncUT, BatchNormRejectsMismatchedChannel) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto channel = shape_env.CreateSymbol(63, MakeShared<InputShapeSource>(0, 3));
  const auto x_shape = gert::SymbolShape({Symbol(2), Symbol(2), Symbol(2), channel});
  const auto parameter_shape = gert::SymbolShape({Symbol(64)});
  InferSymbolShapeContextTestBuilder builder("BatchNorm", "BatchNorm");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("epsilon");
  op_desc->AppendIrAttrName("data_format");
  AttrUtils::SetFloat(op_desc, "epsilon", 0.001F);
  AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  for (const auto &name : {"x", "scale", "offset"}) {
    op_desc->AppendIrInput(name, kIrInputRequired);
    op_desc->AddInputDesc(name, GeTensorDesc());
  }
  for (const auto &name : {"mean", "variance"}) {
    op_desc->AppendIrInput(name, kIrInputOptional);
    op_desc->AddInputDesc(name, GeTensorDesc());
  }
  auto context = builder.AppendInputSymbolTensor(x_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .OutputNum(6)
                     .Build();
  const auto func = GetInferFunc("BatchNorm");
  ASSERT_NE(func, nullptr);
  EXPECT_NE(func(context), GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, BatchNormRejectsMismatchedOptionalVariance) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto channel = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 3));
  const auto x_shape = gert::SymbolShape({Symbol(2), Symbol(2), Symbol(2), channel});
  const auto parameter_shape = gert::SymbolShape({Symbol(64)});
  InferSymbolShapeContextTestBuilder builder("BatchNorm", "BatchNorm");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("epsilon");
  op_desc->AppendIrAttrName("data_format");
  AttrUtils::SetFloat(op_desc, "epsilon", 0.001F);
  AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  for (const auto &name : {"x", "scale", "offset"}) {
    op_desc->AppendIrInput(name, kIrInputRequired);
    op_desc->AddInputDesc(name, GeTensorDesc());
  }
  for (const auto &name : {"mean", "variance"}) {
    op_desc->AppendIrInput(name, kIrInputOptional);
    op_desc->AddInputDesc(name, GeTensorDesc());
  }
  auto context = builder.AppendInputSymbolTensor(x_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .AppendInputSymbolTensor(gert::SymbolShape({Symbol(63)}))
                     .OutputNum(6)
                     .Build();
  const auto func = GetInferFunc("BatchNorm");
  ASSERT_NE(func, nullptr);
  EXPECT_NE(func(context), GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, BatchNormHandlesUnconnectedOptionalStatistics) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto channel = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 3));
  const auto x_shape = gert::SymbolShape({Symbol(2), Symbol(2), Symbol(2), channel});
  const auto parameter_shape = gert::SymbolShape({Symbol(64)});
  InferSymbolShapeContextTestBuilder builder("BatchNorm", "BatchNorm");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("epsilon");
  op_desc->AppendIrAttrName("data_format");
  AttrUtils::SetFloat(op_desc, "epsilon", 0.001F);
  AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  for (const auto &name : {"x", "scale", "offset"}) {
    op_desc->AppendIrInput(name, kIrInputRequired);
    op_desc->AddInputDesc(name, GeTensorDesc());
  }
  op_desc->AppendIrInput("mean", kIrInputOptional);
  op_desc->AppendIrInput("variance", kIrInputOptional);
  auto context = builder.AppendInputSymbolTensor(x_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .AppendInputSymbolTensor(parameter_shape)
                     .OutputNum(6)
                     .Build();
  const auto func = GetInferFunc("BatchNorm");
  ASSERT_NE(func, nullptr);
  EXPECT_EQ(func(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicUtils::StaticCheckEq(channel, Symbol(64)), TriBool::kTrue);
}

/**
 * 测试场景：BNInfer 多输入、单输出的符号 Shape 推导（y 与 x 同形）。
 * 测试输入：x 的符号 Shape 为 [s0, s1]。
 * 期望输出：y 的符号 Shape 与 x 一致，为 [s0, s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBNInfer) {
  TestForElementWise("BNInfer", "BNInfer");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForL2Loss) {
  auto func = GetInferFunc("L2Loss");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto x_shape = gert::SymbolShape({s0, s1});
  InferSymbolShapeContextTestBuilder builder("L2Loss", "L2Loss");

  auto infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);

  ASSERT_EQ(out_shape->GetDimNum(), 0);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSelectV2) {
  auto func = GetInferFunc("SelectV2");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));

  auto condition = gert::SymbolShape({s0, s1});
  auto input_shape0 = gert::SymbolShape({s0, s1});
  auto input_shape1 = gert::SymbolShape({s0, s1});
  InferSymbolShapeContextTestBuilder builder("SelectV2", "selectv2");
  {
    // 全相等
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 5));
    auto condition = gert::SymbolShape({s0, s1});
    auto input_shape0 = gert::SymbolShape({s2, s3});
    auto input_shape1 = gert::SymbolShape({s4, s5});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
  }
  {
    // condition维度数量为1且等于输入的第0维度
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto condition = gert::SymbolShape({s0});
    auto input_shape0 = gert::SymbolShape({s0, s1, s2});
    auto input_shape1 = gert::SymbolShape({s1, s2});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
  }
  {
    // condition维度数量为0
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto condition = gert::SymbolShape({});
    auto input_shape0 = gert::SymbolShape({s0, s1});
    auto input_shape1 = gert::SymbolShape({s2, s3});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
  }
  {
    // condition维度数量不为0或1且维度数量不等于后面的输入
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 5));
    auto s6 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 6));
    auto s7 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 7));
    auto condition = gert::SymbolShape({s0, s1});
    auto input_shape0 = gert::SymbolShape({s2, s3, s4});
    auto input_shape1 = gert::SymbolShape({s5, s6, s7});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape0);
  }
  {
    // condition维度数量大于后面的输入可以进行广播
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 5));
    auto s6 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 6));
    auto s7 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 7));
    auto condition = gert::SymbolShape({s0, s1, s2, s3});
    auto input_shape0 = gert::SymbolShape({s4, s5});
    auto input_shape1 = gert::SymbolShape({s6, s7});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0, s1, s4, s5}));
  }
  {
    // condition和输入的维度不同且无法广播
    builder.Destroy();
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
    auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
    auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
    auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 4));
    auto s5 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 5));
    auto s6 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 6));
    auto s7 = shape_env.CreateSymbol(9, MakeShared<InputShapeSource>(0, 7));
    auto condition = gert::SymbolShape({s0, s1, s2, s3});
    auto input_shape0 = gert::SymbolShape({s4, s5});
    auto input_shape1 = gert::SymbolShape({s6, s7});
    auto infer_context = builder.AppendInputSymbolTensor(condition)
                             .AppendInputSymbolTensor(input_shape0)
                             .AppendInputSymbolTensor(input_shape1)
                             .OutputNum(1)
                             .Build();
    ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBNTrainingUpdateGrad) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));

  InferSymbolShapeContextTestBuilder builder("BNTrainingUpdateGrad", "BNTrainingUpdateGrad");
  auto x_shape = gert::SymbolShape({s0, s1, s2, s3});
  auto batch_variance = gert::SymbolShape({s3});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(batch_variance)
                           .AppendInputSymbolTensor(batch_variance)
                           .OutputNum(2)
                           .Build();

  const auto func = GetInferFunc("BNTrainingUpdateGrad");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s3});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGatherShapes) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));

  auto x1_shape = gert::SymbolShape({s0, s1, s2, s3});
  auto x2_shape = gert::SymbolShape({s0, s1});

  InferSymbolShapeContextTestBuilder builder("GatherShapes", "GatherShapes");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axes");
  std::vector<std::vector<int64_t>> axes = {{0, 1}, {0, 3}, {1, 0}};
  AttrUtils::SetListListInt(op_desc, "axes", axes);
  op_desc->AddDynamicInputDesc("x", 2, true);
  auto infer_context = builder.AppendInputSymbolTensor(x1_shape).AppendInputSymbolTensor(x2_shape).OutputNum(1).Build();

  const auto func = GetInferFunc("GatherShapes");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = std::vector<Expression>{Symbol(axes.size())};
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)), expect_shape);

  // 校验axes异常
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axes");
  std::vector<std::vector<int64_t>> axes1 = {};
  AttrUtils::SetListListInt(op_desc, "axes", axes1);
  op_desc->AddDynamicInputDesc("x", 2, true);
  infer_context = builder.AppendInputSymbolTensor(x1_shape).AppendInputSymbolTensor(x2_shape).OutputNum(1).Build();
  ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axes");
  std::vector<std::vector<int64_t>> axes2 = {{0}};
  AttrUtils::SetListListInt(op_desc, "axes", axes2);
  op_desc->AddDynamicInputDesc("x", 2, true);
  infer_context = builder.AppendInputSymbolTensor(x1_shape).AppendInputSymbolTensor(x2_shape).OutputNum(1).Build();
  ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axes");
  std::vector<std::vector<int64_t>> axes3 = {{2, 0}};
  AttrUtils::SetListListInt(op_desc, "axes", axes3);
  op_desc->AddDynamicInputDesc("x", 2, true);
  infer_context = builder.AppendInputSymbolTensor(x1_shape).AppendInputSymbolTensor(x2_shape).OutputNum(1).Build();
  ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axes");
  std::vector<std::vector<int64_t>> axes4 = {{1, 2}};
  AttrUtils::SetListListInt(op_desc, "axes", axes4);
  op_desc->AddDynamicInputDesc("x", 2, true);
  infer_context = builder.AppendInputSymbolTensor(x1_shape).AppendInputSymbolTensor(x2_shape).OutputNum(1).Build();
  ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSparseToDense) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));

  auto x1_shape = gert::SymbolShape({s0, s1, s2, s3});
  auto x2_shape = gert::SymbolShape({Symbol(2)});

  std::vector<ge::Expression> symbol_value = {Symbol(1), s0};
  InferSymbolShapeContextTestBuilder builder("SparseToDense", "SparseToDense");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  auto infer_context = builder.AppendInputSymbolTensor(x1_shape)
                           .AppendInputSymbolTensor(x2_shape, true, &symbol_value)
                           .OutputNum(1)
                           .Build();

  const auto func = GetInferFunc("SparseToDense");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)), symbol_value);

  // SymbolicValue为空
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  infer_context = builder.AppendInputSymbolTensor(x1_shape).AppendInputSymbolTensor(x2_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

  // DataType异常
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT8));
  infer_context = builder.AppendInputSymbolTensor(x1_shape)
                      .AppendInputSymbolTensor(x2_shape, true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

  // 常量不为int
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  symbol_value = {Symbol(1.1), Symbol(2)};
  infer_context = builder.AppendInputSymbolTensor(x1_shape)
                      .AppendInputSymbolTensor(x2_shape, true, &symbol_value)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForDiagPartD) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 4));

  InferSymbolShapeContextTestBuilder builder("DiagPartD", "diagpartd");
  auto x_shape = gert::SymbolShape({s0, s1, s2, s3});
  auto assist = gert::SymbolShape({s0, s1, s2, s3});
  auto op_descPtr = builder.GetOrCreateOpDescPtr();
  auto infer_context = builder.AppendInputSymbolTensor(x_shape).AppendInputSymbolTensor(assist).OutputNum(1).Build();

  const auto func = GetInferFunc("DiagPartD");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
}

static void RunMatrixDiagV2InferSymbolShapeTest(const gert::SymbolShape &diagonal_shape,
                                                const std::vector<Expression> &k_value,
                                                const std::vector<Expression> *num_rows_value,
                                                const std::vector<Expression> *num_cols_value,
                                                const gert::SymbolShape &expect_shape,
                                                const graphStatus expect_status) {
  InferSymbolShapeContextTestBuilder builder("MatrixDiagV2", "matrixdiagv2");
  const auto scalar_shape = gert::SymbolShape();
  builder.AppendInputSymbolTensor(diagonal_shape)
      .AppendInputSymbolTensor(scalar_shape, true, &k_value)
      .AppendInputSymbolTensor(scalar_shape, num_rows_value != nullptr, num_rows_value)
      .AppendInputSymbolTensor(scalar_shape, num_cols_value != nullptr, num_cols_value)
      .AppendInputSymbolTensor(scalar_shape)
      .OutputNum(1);

  auto infer_context = builder.Build();
  const auto func = GetInferFunc("MatrixDiagV2");
  ASSERT_TRUE(func != nullptr);
  if (expect_status == ge::GRAPH_SUCCESS) {
    ASSERT_EQ(func(infer_context), expect_status);
    ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  } else {
    ASSERT_NE(func(infer_context), ge::GRAPH_SUCCESS);
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiagV2NumRowsColsDefault) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto batch = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  auto diag_len = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto diagonal_shape = gert::SymbolShape({batch, diag_len});
  const std::vector<Expression> k_value = {Symbol(0)};
  const std::vector<Expression> unknown_dim_value = {Symbol(ge::UNKNOWN_DIM)};

  RunMatrixDiagV2InferSymbolShapeTest(diagonal_shape, k_value, &unknown_dim_value, &unknown_dim_value,
                                      gert::SymbolShape({batch, diag_len, diag_len}), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiagV2MissingNumRowsValue) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto batch = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  auto diag_len = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto diagonal_shape = gert::SymbolShape({batch, diag_len});
  const std::vector<Expression> k_value = {Symbol(0)};
  const std::vector<Expression> num_cols_value = {diag_len};

  RunMatrixDiagV2InferSymbolShapeTest(diagonal_shape, k_value, nullptr, &num_cols_value,
                                      gert::SymbolShape({batch, diag_len, diag_len}), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiagV2MissingNumColsValue) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto batch = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  auto diag_len = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto diagonal_shape = gert::SymbolShape({batch, diag_len});
  const std::vector<Expression> k_value = {Symbol(0)};
  const std::vector<Expression> num_rows_value = {diag_len};

  RunMatrixDiagV2InferSymbolShapeTest(diagonal_shape, k_value, &num_rows_value, nullptr,
                                      gert::SymbolShape({batch, diag_len, diag_len}), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiagV2NumRowsLessThanMin) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto batch = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  const auto diagonal_shape = gert::SymbolShape({batch, Symbol(3)});
  const std::vector<Expression> k_value = {Symbol(0)};
  const std::vector<Expression> num_rows_value = {Symbol(2)};
  const std::vector<Expression> num_cols_value = {Symbol(3)};

  RunMatrixDiagV2InferSymbolShapeTest(diagonal_shape, k_value, &num_rows_value, &num_cols_value, gert::SymbolShape(),
                                      ge::GRAPH_PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiagV2NumColsLessThanMin) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto batch = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  const auto diagonal_shape = gert::SymbolShape({batch, Symbol(3)});
  const std::vector<Expression> k_value = {Symbol(0)};
  const std::vector<Expression> num_rows_value = {Symbol(3)};
  const std::vector<Expression> num_cols_value = {Symbol(2)};

  RunMatrixDiagV2InferSymbolShapeTest(diagonal_shape, k_value, &num_rows_value, &num_cols_value, gert::SymbolShape(),
                                      ge::GRAPH_PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForPadV3) {
  const auto func = GetInferFunc("PadV3");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("PadV3", "padv3");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  // 正常场景1： paddings 的shape是[n,2] n-input 的 dim number
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto paddings_shape = gert::SymbolShape({ge::Symbol(3), ge::Symbol(2)});
  auto paddings = std::vector<Expression>{Symbol(1), Symbol(2), Symbol(2), Symbol(1), Symbol(3), Symbol(3)};
  string mode = "reflect";
  bool paddings_contiguous = true;
  op_desc->AppendIrAttrName("mode");
  AttrUtils::SetStr(op_desc, "mode", mode);
  op_desc->AppendIrAttrName("paddings_contiguous");
  AttrUtils::SetBool(op_desc, "paddings_contiguous", paddings_contiguous);

  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                           .OutputNum(1)
                           .Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  auto expect_shape = gert::SymbolShape(
      {s0 + ge::Symbol(1) + ge::Symbol(2), s1 + ge::Symbol(2) + ge::Symbol(1), s2 + ge::Symbol(3) + ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 正常场景2：paddings_contiguous为false
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  mode = "edge";
  paddings_contiguous = false;
  op_desc->AppendIrAttrName("mode");
  AttrUtils::SetStr(op_desc, "mode", mode);
  op_desc->AppendIrAttrName("paddings_contiguous");
  AttrUtils::SetBool(op_desc, "paddings_contiguous", paddings_contiguous);
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape(
      {s0 + ge::Symbol(1) + ge::Symbol(1), s1 + ge::Symbol(2) + ge::Symbol(3), s2 + ge::Symbol(2) + ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 异常场景1：the paddings type is not int32 or int64
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT8));
  op_desc->AppendIrAttrName("mode");
  AttrUtils::SetStr(op_desc, "mode", mode);
  op_desc->AppendIrAttrName("paddings_contiguous");
  AttrUtils::SetBool(op_desc, "paddings_contiguous", paddings_contiguous);
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景2：the paddings num is not twice of the input rank
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  op_desc->AppendIrAttrName("mode");
  AttrUtils::SetStr(op_desc, "mode", mode);
  op_desc->AppendIrAttrName("paddings_contiguous");
  AttrUtils::SetBool(op_desc, "paddings_contiguous", paddings_contiguous);
  paddings_shape = gert::SymbolShape({ge::Symbol(2), ge::Symbol(2)});
  paddings = std::vector<Expression>{Symbol(1), Symbol(2), Symbol(2), Symbol(1)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_PARAM_INVALID);

  // 异常场景3：the paddings are null
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  paddings = {};
  op_desc->AppendIrAttrName("mode");
  AttrUtils::SetStr(op_desc, "mode", mode);
  op_desc->AppendIrAttrName("paddings_contiguous");
  AttrUtils::SetBool(op_desc, "paddings_contiguous", paddings_contiguous);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForUnsortedSegmentMin) {
  const auto func = GetInferFunc("UnsortedSegmentMin");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("UnsortedSegmentMin", "unsortedsegmentmin");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto segment_ids = gert::SymbolShape({s0});
  auto segment_num = gert::SymbolShape({Symbol(1)});
  auto segment_val = std::vector<Expression>{Symbol(5)};

  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(segment_ids)
                           .AppendInputSymbolTensor(segment_num, true, &segment_val)
                           .OutputNum(1)
                           .Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(5), s1, s2}));

  // 异常场景1：segment_num 无值（非数据依赖常量），符号化推导不支持，返回 UNSUPPORTED 走 fallback
  builder.Destroy();
  segment_num = gert::SymbolShape({s0, s1});
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(segment_ids)
                      .AppendInputSymbolTensor(segment_num)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

  // 异常场景2：segment_num 维度size为1, value size不为1
  builder.Destroy();
  segment_num = gert::SymbolShape({Symbol(2)});
  segment_val = std::vector<Expression>{Symbol(2), Symbol(3)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(segment_ids)
                      .AppendInputSymbolTensor(segment_num, true, &segment_val)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForUnsortedSegmentMinScalarNumSegments) {
  const auto func = GetInferFunc("UnsortedSegmentMin");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("UnsortedSegmentMin", "unsortedsegmentmin");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto segment_ids = gert::SymbolShape({s0});
  auto segment_val = std::vector<Expression>{Symbol(5)};
  const auto expect_output = SymbolicInferUtil::GetSymbolDims(gert::SymbolShape({Symbol(5), s1, s2}));

  // Destroy 后 OpDesc 会被重置，每个场景需重建输入 desc
  auto rebuild_desc = [&builder]() {
    builder.Destroy();
    auto desc = builder.GetOrCreateOpDescPtr();
    desc->AddInputDesc(GeTensorDesc());
    desc->AddInputDesc(GeTensorDesc());
    desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  };

  // 场景1：num_segments 为 scalar（rank 0），单元素值，应推导成功
  rebuild_desc();
  auto segment_num = gert::SymbolShape({});
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(segment_ids)
                           .AppendInputSymbolTensor(segment_num, true, &segment_val)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)), expect_output);

  // 场景2：num_segments 为 rank 2（如 [1,1]），单元素值，应推导成功
  rebuild_desc();
  segment_num = gert::SymbolShape({Symbol(1), Symbol(1)});
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(segment_ids)
                      .AppendInputSymbolTensor(segment_num, true, &segment_val)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)), expect_output);

  // 场景3：value 多元素（无论 rank）仍应拒绝
  rebuild_desc();
  segment_num = gert::SymbolShape({});
  auto multi_val = std::vector<Expression>{Symbol(5), Symbol(6)};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(segment_ids)
                      .AppendInputSymbolTensor(segment_num, true, &multi_val)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 场景4：value 单元素但非 const（运行时确定的符号），应返回 UNSUPPORTED 走 fallback
  rebuild_desc();
  segment_num = gert::SymbolShape({Symbol(1)});
  auto symbol_val = std::vector<Expression>{Symbol("ns")};
  infer_context = builder.AppendInputSymbolTensor(input_shape)
                      .AppendInputSymbolTensor(segment_ids)
                      .AppendInputSymbolTensor(segment_num, true, &symbol_val)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGatherV2NonConstAxis) {
  const auto func = GetInferFunc("GatherV2");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("GatherV2", "gatherv2");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("batch_dims");
  AttrUtils::SetInt(op_desc, "batch_dims", 0);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  // axis 值存在但非 const（运行时确定的符号），应返回 UNSUPPORTED 走 fallback
  auto axis_val = std::vector<Expression>{Symbol("ax")};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                           .AppendInputSymbolTensor(gert::SymbolShape())
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &axis_val)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConcatNonConstAxis) {
  const auto func = GetInferFunc("Concat");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("Concat", "concat");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  op_desc->AddInputDesc(GeTensorDesc());
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(1, 0));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(1, 1));

  // axis（输入0）值存在但非 const，应返回 UNSUPPORTED 走 fallback
  auto axis_val = std::vector<Expression>{Symbol("cd")};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape(), true, &axis_val)
                           .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForSparseSoftmaxCrossEntropyWithLogits) {
  const auto func = GetInferFunc("SparseSoftmaxCrossEntropyWithLogits");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("SparseSoftmaxCrossEntropyWithLogits",
                                             "sparsesoftmaxcrossentropywithlogits");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));

  auto input_shape = gert::SymbolShape({s0, s1});
  auto label = gert::SymbolShape({s0});

  auto infer_context = builder.AppendInputSymbolTensor(input_shape).AppendInputSymbolTensor(label).OutputNum(2).Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({s0, s1}));
}

// set flattenV2 attrs
void SetFlattenV2Attrs(InferSymbolShapeContextTestBuilder &builder, int axis, int end_axis) {
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetInt(op_desc, "axis", axis);
  op_desc->AppendIrAttrName("end_axis");
  AttrUtils::SetInt(op_desc, "end_axis", end_axis);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFlattenV2) {
  const auto func = GetInferFunc("FlattenV2");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("FlattenV2", "flattenV2");

  // 正常场景1：不传入axis和end_axis值，展平所有维度
  // input_shape={s0, s1, s2}
  // 期望out_shape={s0, s1 * s2}
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto op_desc = builder.GetOrCreateOpDescPtr();
  SetFlattenV2Attrs(builder, 1, -1);
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1 * s2});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 正常场景2：传入axis和end_axis值，展平所有维度
  // input_shape={s0, s1, s2, s3}  axis=2, end_axis=3
  // 期望out_shape={s0, s1, s2 * s3}
  builder.Destroy();
  auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  input_shape = gert::SymbolShape({s0, s1, s2, s3});
  SetFlattenV2Attrs(builder, 2, 3);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  expect_shape = gert::SymbolShape({s0, s1, s2 * s3});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);

  // 异常场景1：axis值超出范围
  builder.Destroy();
  SetFlattenV2Attrs(builder, 4, 3);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景2：end_axis值超出范围
  builder.Destroy();
  SetFlattenV2Attrs(builder, 2, 4);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景3：axis大于end_axis
  builder.Destroy();
  SetFlattenV2Attrs(builder, 3, 2);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);

  // 异常场景4：输入shape idm=1，axis和end_axis值都为默认值
  builder.Destroy();
  input_shape = gert::SymbolShape({s0});
  SetFlattenV2Attrs(builder, 1, -1);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

void EXPECT_BatchMatMulV3TestCommon(const gert::SymbolShape &x1, const gert::SymbolShape &x2, bool adj_x1, bool adj_x2,
                                    const gert::SymbolShape &expect_out, graphStatus expect_status) {
  auto func = GetInferFunc("BatchMatMulV3");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("BatchMatMulV3", "batchmatmulv3");

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("adj_x1");
  op_desc->AppendIrAttrName("adj_x2");
  AttrUtils::SetBool(op_desc, "adj_x1", adj_x1);
  AttrUtils::SetBool(op_desc, "adj_x2", adj_x2);

  auto infer_context = builder.AppendInputSymbolTensor(x1).AppendInputSymbolTensor(x2).OutputNum(1).Build();
  ASSERT_TRUE(func(infer_context) == expect_status);
  if (expect_status != GRAPH_SUCCESS) {
    return;
  }
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_TRUE(*out_shape == expect_out);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBatchMatMulV3) {
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));

    auto c1 = Symbol(1);
    // x1, x2仅有1维
    EXPECT_BatchMatMulV3TestCommon(gert::SymbolShape({s0}), gert::SymbolShape({s0}), false, false,
                                   gert::SymbolShape({c1, c1}), GRAPH_SUCCESS);

    // 两个张量维度不同
    EXPECT_BatchMatMulV3TestCommon(gert::SymbolShape({s0, s1, s2, s3, s4}), gert::SymbolShape({s2, s4, s3}), false,
                                   false, gert::SymbolShape({s0, s1, s2, s3, s3}), GRAPH_SUCCESS);

    EXPECT_BatchMatMulV3TestCommon(gert::SymbolShape({s2, s4, s3}), gert::SymbolShape({s0, s1, s2, s3, s4}), false,
                                   false, gert::SymbolShape({s0, s1, s2, s4, s4}), GRAPH_SUCCESS);
    // x1可广播
    EXPECT_BatchMatMulV3TestCommon(gert::SymbolShape({c1, s4, s3}), gert::SymbolShape({s0, s1, s2, s3, s4}), false,
                                   false, gert::SymbolShape({s0, s1, s2, s4, s4}), GRAPH_SUCCESS);

    // adj为true
    EXPECT_BatchMatMulV3TestCommon(gert::SymbolShape({s0, s1, s2, s3, s4}), gert::SymbolShape({s2, s4, s3}), true, true,
                                   gert::SymbolShape({s0, s1, s2, s4, s4}), GRAPH_SUCCESS);
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
    auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
    auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
    auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 4));
    auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 5));
    auto kThree = ge::Symbol(3);

    EXPECT_BatchMatMulV3TestCommon(gert::SymbolShape({s0, kThree, s1}), gert::SymbolShape({s2, s3, s4}), false, false,
                                   gert::SymbolShape({s2, kThree, s4}), GRAPH_SUCCESS);
    const std::vector<SymbolCheckInfo> guard_infos = shape_env.GetAllSymbolCheckInfos();
    ASSERT_EQ(guard_infos.size(), 1);
    const std::set<std::string> expect_guard = {"ExpectEq(1, s0)"};
    for (auto &iter : guard_infos) {
      EXPECT_NE(expect_guard.find(std::string(iter.expr.Str().get())), expect_guard.end());
    }
    const std::vector<SymbolCheckInfo> assert_infos = shape_env.GetAllSymbolAssertInfos();
    ASSERT_EQ(assert_infos.size(), 1);
    const std::set<std::string> assert_guard = {"ExpectEq(s1, s3)"};
    for (auto &iter : assert_infos) {
      EXPECT_NE(assert_guard.find(std::string(iter.expr.Str().get())), assert_guard.end());
    }
  }
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEmbeddingHashTableLookupOrInsert) {
  const auto func = GetInferFunc("EmbeddingHashTableLookupOrInsert");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("EmbeddingHashTableLookupOrInsert", "embeddinghashtablelookuporinsert");

  // 正常场景1：
  // table_handle_shape={s0}  keys_shape={s1, s2, s3} bucket_size=10 embedding_dim=3
  // 期望out_shape={s1 * s2 * s3, 3}
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  auto table_handle_shape = gert::SymbolShape({s0});
  auto keys_shape = gert::SymbolShape({s1, s2, s3});
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("bucket_size");
  AttrUtils::SetInt(op_desc, "bucket_size", 10);
  op_desc->AppendIrAttrName("embedding_dim");
  AttrUtils::SetInt(op_desc, "embedding_dim", 3);
  auto infer_context =
      builder.AppendInputSymbolTensor(table_handle_shape).AppendInputSymbolTensor(keys_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s1 * s2 * s3, Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTopKV2) {
  const auto func = GetInferFunc("TopKV2");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("TopKV2", "topkv2");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  // 正常场景1：
  // x_shape={s0, s1, s2, s3} k=2 dim=2
  // 期望out_shape={s0, s1, 2, s3}
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto x_shape = gert::SymbolShape({s0, s1, s2, s3});
  auto k_value = std::vector<ge::Expression>{Symbol(2)};

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("sorted");
  AttrUtils::SetBool(op_desc, "sorted", true);
  op_desc->AppendIrAttrName("dim");
  AttrUtils::SetInt(op_desc, "dim", 2);
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &k_value)
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1, Symbol(2), s3});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);

  // 正常场景2：使用负维度
  // x_shape={s0, s1, s2, s3} k=2 dim=-1
  // 期望out_shape={s0, s1, s2, 2}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("sorted");
  AttrUtils::SetBool(op_desc, "sorted", true);
  op_desc->AppendIrAttrName("dim");
  AttrUtils::SetInt(op_desc, "dim", -1);
  auto infer_context2 = builder.AppendInputSymbolTensor(x_shape)
                            .AppendInputSymbolTensor(gert::SymbolShape(), true, &k_value)
                            .OutputNum(2)
                            .Build();
  ASSERT_EQ(func(infer_context2), ge::GRAPH_SUCCESS);
  auto expect_shape2 = gert::SymbolShape({s0, s1, s2, Symbol(2)});
  ASSERT_EQ(*infer_context2->GetOutputSymbolShape(0), expect_shape2);
  ASSERT_EQ(*infer_context2->GetOutputSymbolShape(1), expect_shape2);

  // 异常场景1：维度越界
  // x_shape={s0, s1, s2, s3} k=2 dim=4 (超出维度范围)
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("sorted");
  AttrUtils::SetBool(op_desc, "sorted", true);
  op_desc->AppendIrAttrName("dim");
  AttrUtils::SetInt(op_desc, "dim", 4);  // 超出维度范围
  auto infer_context3 = builder.AppendInputSymbolTensor(x_shape)
                            .AppendInputSymbolTensor(gert::SymbolShape(), true, &k_value)
                            .OutputNum(2)
                            .Build();
  ASSERT_EQ(func(infer_context3), ge::PARAM_INVALID);

  // 异常场景2：k值大于维度大小
  // x_shape={s0, s1, 1, s3} k=2 dim=2 (k > 维度大小)
  builder.Destroy();
  x_shape = gert::SymbolShape({s0, s1, Symbol(1), s3});  // k=2 > 维度大小1
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("sorted");
  AttrUtils::SetBool(op_desc, "sorted", true);
  op_desc->AppendIrAttrName("dim");
  AttrUtils::SetInt(op_desc, "dim", 2);
  auto infer_context4 = builder.AppendInputSymbolTensor(x_shape)
                            .AppendInputSymbolTensor(gert::SymbolShape(), true, &k_value)
                            .OutputNum(2)
                            .Build();
  ASSERT_EQ(func(infer_context4), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForArgMaxWithValue) {
  const auto func = GetInferFunc("ArgMaxWithValue");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("ArgMaxWithValue", "argmaxwithvalue");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  // 正常场景1：keep_dims=false
  // x_shape={s0, s1, s2, s3} dimension=2 keep_dims=false
  // 期望out_shape={s0, s1, s3}
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto x_shape = gert::SymbolShape({s0, s1, s2, s3});

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", 2);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", false);
  auto infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1, s3});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);

  // 正常场景2：keep_dims=true
  // x_shape={s0, s1, s2, s3} dimension=2 keep_dims=true
  // 期望out_shape={s0, s1, 1, s3}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", 2);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", true);
  auto infer_context2 = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context2), ge::GRAPH_SUCCESS);
  auto expect_shape2 = gert::SymbolShape({s0, s1, kSymbolOne, s3});
  ASSERT_EQ(*infer_context2->GetOutputSymbolShape(0), expect_shape2);
  ASSERT_EQ(*infer_context2->GetOutputSymbolShape(1), expect_shape2);

  // 正常场景3：使用负维度
  // x_shape={s0, s1, s2, s3} dimension=-1 keep_dims=false
  // 期望out_shape={s0, s1, s2}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", -1);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", false);
  auto infer_context3 = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context3), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context3->GetOutputSymbolShape(0), gert::SymbolShape({s0, s1, s2}));
  ASSERT_EQ(*infer_context3->GetOutputSymbolShape(1), gert::SymbolShape({s0, s1, s2}));

  // 异常场景：维度越界
  // x_shape={s0, s1, s2, s3} dimension=4 (超出维度范围)
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", 4);  // 超出维度范围
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", false);
  auto infer_context4 = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context4), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForArgMinWithValue) {
  const auto func = GetInferFunc("ArgMinWithValue");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("ArgMinWithValue", "argminwithvalue");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  // 正常场景1：keep_dims=false
  // x_shape={s0, s1, s2, s3} dimension=2 keep_dims=false
  // 期望out_shape={s0, s1, s3}
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto x_shape = gert::SymbolShape({s0, s1, s2, s3});

  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", 2);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", false);
  auto infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape({s0, s1, s3});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);

  // 正常场景2：keep_dims=true
  // x_shape={s0, s1, s2, s3} dimension=2 keep_dims=true
  // 期望out_shape={s0, s1, 1, s3}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", 2);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", true);
  auto infer_context2 = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context2), ge::GRAPH_SUCCESS);
  auto expect_shape2 = gert::SymbolShape({s0, s1, kSymbolOne, s3});
  ASSERT_EQ(*infer_context2->GetOutputSymbolShape(0), expect_shape2);
  ASSERT_EQ(*infer_context2->GetOutputSymbolShape(1), expect_shape2);

  // 正常场景3：使用负维度
  // x_shape={s0, s1, s2, s3} dimension=-1 keep_dims=false
  // 期望out_shape={s0, s1, s2}
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", -1);
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", false);
  auto infer_context3 = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context3), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context3->GetOutputSymbolShape(0), gert::SymbolShape({s0, s1, s2}));
  ASSERT_EQ(*infer_context3->GetOutputSymbolShape(1), gert::SymbolShape({s0, s1, s2}));

  // 异常场景：维度越界
  // x_shape={s0, s1, s2, s3} dimension=4 (超出维度范围)
  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", 4);  // 超出维度范围
  op_desc->AppendIrAttrName("keep_dims");
  AttrUtils::SetBool(op_desc, "keep_dims", false);
  auto infer_context4 = builder.AppendInputSymbolTensor(x_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context4), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIndexNormalCases) {
  auto func = GetInferFunc("Index");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  // 创建符号
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 4));
  auto s5 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 5));

  // 输入形状
  auto x_shape = gert::SymbolShape({s0, s1, s2, s3, s4, s5});
  auto strides_shape1 = gert::SymbolShape({Symbol(4)});
  auto indices_shape1 = gert::SymbolShape({s4, Symbol(1)});
  auto indices_shape2 = gert::SymbolShape({Symbol(1), s5});
  auto indices_shape3 = gert::SymbolShape({s4, s5});

  InferSymbolShapeContextTestBuilder builder("Index", "index");

  // 正常场景1：无索引张量，输出形状与输入相同
  // x_shape={s0, s1, s2, s3, s4, s5} sizes=[0, 0, 0, 0, 0, 0] 无索引张量
  // 期望out_shape={s0, s1, s2, s3, s4, s5}
  std::vector<ge::Expression> sizes_value = {Symbol(0), Symbol(0), Symbol(0), Symbol(0), Symbol(0), Symbol(0)};
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &sizes_value)
                           .AppendInputSymbolTensor(strides_shape1)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(*out_shape, x_shape);

  // 正常场景2：有不连续索引张量，且indices需要广播
  // x_shape={s0, s1, s2, s3, s4, s5} sizes=[1, 0, 1, 0, 1, 0] 索引形状=[s4, 1], [1, s5], [s4, s5]
  // 期望out_shape={s4, s5, s1, s3, s5}
  builder.Destroy();
  std::vector<ge::Expression> sizes_value2 = {Symbol(1), Symbol(0), Symbol(1), Symbol(0), Symbol(1), Symbol(0)};
  infer_context = builder.AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &sizes_value2)
                      .AppendInputSymbolTensor(strides_shape1)
                      .AppendInputSymbolTensor(indices_shape1)
                      .AppendInputSymbolTensor(indices_shape2)
                      .AppendInputSymbolTensor(indices_shape3)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);
  auto expect_shape2 = gert::SymbolShape({s4, s5, s1, s3, s5});
  ASSERT_EQ(*out_shape, expect_shape2);

  // 正常场景3：有连续索引张量，indices不需要广播
  // x_shape={s0, s1, s2, s3, s4, s5} sizes=[0, 1, 1, 1, 0, 0] 索引形状=[s4, 1], [1, s5], [s4, s5]
  // 期望out_shape={s0, s4, s5, s4, s5}
  builder.Destroy();
  std::vector<ge::Expression> sizes_value3 = {Symbol(0), Symbol(1), Symbol(1), Symbol(1), Symbol(0), Symbol(0)};
  infer_context = builder.AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &sizes_value3)
                      .AppendInputSymbolTensor(strides_shape1)
                      .AppendInputSymbolTensor(indices_shape1)
                      .AppendInputSymbolTensor(indices_shape2)
                      .AppendInputSymbolTensor(indices_shape3)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  out_shape = infer_context->GetOutputSymbolShape(0);
  auto expect_shape3 = gert::SymbolShape({s0, s4, s5, s4, s5});
  ASSERT_EQ(*out_shape, expect_shape3);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForIndexExceptionCases) {
  auto func = GetInferFunc("Index");
  ASSERT_TRUE(func != nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  // 创建符号
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s4 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 4));

  // 输入形状
  auto x_shape = gert::SymbolShape({s0, s1, s2, s3});

  // 异常场景1：sizes包含非常量值
  // x_shape={s0, s1, s2, s3} sizes=[s0, 0, 0, 0] 包含非常量值
  // 期望返回UNSUPPORTED
  InferSymbolShapeContextTestBuilder builder("Index", "index");
  std::vector<ge::Expression> sizes_value4 = {s0, Symbol(0), Symbol(0), Symbol(0)};
  auto strides_shape4 = gert::SymbolShape({Symbol(4)});
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &sizes_value4)
                           .AppendInputSymbolTensor(strides_shape4)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

  // 异常场景2：索引张量为null（通过不添加索引张量模拟）
  // x_shape={s0, s1, s2, s3} sizes=[1, 0, 0, 0] 缺少索引张量
  // 期望返回UNSUPPORTED
  builder.Destroy();
  std::vector<ge::Expression> sizes_value5 = {Symbol(1), Symbol(0), Symbol(0), Symbol(0)};
  auto strides_shape5 = gert::SymbolShape({Symbol(4)});
  infer_context = builder.AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &sizes_value5)
                      .AppendInputSymbolTensor(strides_shape5)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);

  // 异常场景3：广播失败的情况（索引形状不兼容）
  // x_shape={s0, s1, s2, s3} sizes=[1, 1, 0, 0] 索引形状=[s4], [s4, s0]
  // 期望返回GRAPH_FAILED
  builder.Destroy();
  std::vector<ge::Expression> sizes_value6 = {Symbol(1), Symbol(1), Symbol(0), Symbol(0)};
  auto strides_shape6 = gert::SymbolShape({Symbol(4)});
  auto indices_shape6_1 = gert::SymbolShape({s4});
  auto indices_shape6_2 = gert::SymbolShape({s4, s0});
  infer_context = builder.AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape(), true, &sizes_value6)
                      .AppendInputSymbolTensor(strides_shape6)
                      .AppendInputSymbolTensor(indices_shape6_1)
                      .AppendInputSymbolTensor(indices_shape6_2)
                      .OutputNum(1)
                      .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_FAILED);
}

// Helper function to test FlashAttentionScore with different layouts
void TestFlashAttentionScoreLayout(InferSymbolShapeContextTestBuilder &builder, const gert::SymbolShape &query_shape,
                                   const gert::SymbolShape &key_shape, const gert::SymbolShape &value_shape,
                                   const gert::SymbolShape &expected_softmax_shape,
                                   const gert::SymbolShape &expected_attention_out_shape,
                                   const std::string &input_layout, DataType input_dtype = DT_FLOAT,
                                   int64_t head_num = 8) {
  builder.Destroy();
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("scale_value");
  AttrUtils::SetFloat(op_desc, "scale_value", 1.00);
  op_desc->AppendIrAttrName("keep_prob");
  AttrUtils::SetFloat(op_desc, "keep_prob", 1.0);
  op_desc->AppendIrAttrName("pre_tokens");
  AttrUtils::SetInt(op_desc, "pre_tokens", 1);
  op_desc->AppendIrAttrName("next_tokens");
  AttrUtils::SetInt(op_desc, "next_tokens", 1);
  op_desc->AppendIrAttrName("head_num");
  AttrUtils::SetInt(op_desc, "head_num", head_num);
  op_desc->AppendIrAttrName("input_layout");
  AttrUtils::SetStr(op_desc, "input_layout", input_layout);

  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, input_dtype));
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc());

  auto infer_context = builder.AppendInputSymbolTensor(query_shape)
                           .AppendInputSymbolTensor(key_shape)
                           .AppendInputSymbolTensor(value_shape)
                           .OutputNum(4)
                           .Build();

  const auto func = GetInferFunc("FlashAttentionScore");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);

  // Check output shapes
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expected_softmax_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), expected_softmax_shape);

  auto expected_softmax_out_shape = gert::SymbolShape({Symbol(0), Symbol(0), Symbol(0), Symbol(0)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), expected_softmax_out_shape);

  ASSERT_EQ(*infer_context->GetOutputSymbolShape(3), expected_attention_out_shape);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFlashAttentionScore) {
  InferSymbolShapeContextTestBuilder builder("FlashAttentionScore", "flashAttentionScore");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  // Create symbols for dimensions
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));   // batch size
  auto s1 = shape_env.CreateSymbol(32, MakeShared<InputShapeSource>(0, 1));  // sequence length
  auto s2 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 2));  // hidden dimension
  auto s3 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 3));   // head number
  auto s4 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 4));   // dimension per head
  auto s5 = shape_env.CreateSymbol(32, MakeShared<InputShapeSource>(0, 5));  // time dimension

  // Create head_num variable
  const int64_t head_num = 8;

  // Test BSH layout
  // Input: query/key/value shape = [s0, s1, s2], head_num = 8, input_layout = "BSH"
  // Expected output:
  //   softmax_max: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_sum: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_out: [0, 0, 0, 0]
  //   attention_out: [s0, s1, s2]
  auto query_shape_bsh = gert::SymbolShape({s0, s1, s2});
  auto key_shape_bsh = gert::SymbolShape({s0, s1, s2});
  auto value_shape_bsh = gert::SymbolShape({s0, s1, s2});
  auto expected_softmax_shape_bsh = gert::SymbolShape({s0, Symbol(head_num), s1, Symbol(8)});
  auto expected_attention_out_bsh = gert::SymbolShape({s0, s1, s2});
  TestFlashAttentionScoreLayout(builder, query_shape_bsh, key_shape_bsh, value_shape_bsh, expected_softmax_shape_bsh,
                                expected_attention_out_bsh, "BSH");

  // Test BSH layout and head num = 0
  // Input: query/key/value shape = [s0, s1, s2], head_num = 0, input_layout = "BSH"
  // Expected output:
  //   softmax_max: [s0, Symbol(0), s1, Symbol(8)]
  //   softmax_sum: [s0, Symbol(0), s1, Symbol(8)]
  //   softmax_out: [0, 0, 0, 0]
  //   attention_out: [s0, s1, s2]
  auto expected_softmax_shape_bsh_0 = gert::SymbolShape({s0, Symbol(0), s1, Symbol(8)});
  auto expected_attention_out_bsh_0 = gert::SymbolShape({s0, s1, Symbol(0)});
  TestFlashAttentionScoreLayout(builder, query_shape_bsh, key_shape_bsh, value_shape_bsh, expected_softmax_shape_bsh_0,
                                expected_attention_out_bsh_0, "BSH", DT_FLOAT, 0);

  // Test SBH layout
  // Input: query/key/value shape = [s1, s0, s2], head_num = 8, input_layout = "SBH"
  // Expected output:
  //   softmax_max: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_sum: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_out: [0, 0, 0, 0]
  //   attention_out: [s1, s0, s2]
  auto query_shape_sbh = gert::SymbolShape({s1, s0, s2});
  auto key_shape_sbh = gert::SymbolShape({s1, s0, s2});
  auto value_shape_sbh = gert::SymbolShape({s1, s0, s2});
  auto expected_softmax_shape_sbh = gert::SymbolShape({s0, Symbol(head_num), s1, Symbol(8)});
  auto expected_attention_out_sbh = gert::SymbolShape({s1, s0, s2});
  TestFlashAttentionScoreLayout(builder, query_shape_sbh, key_shape_sbh, value_shape_sbh, expected_softmax_shape_sbh,
                                expected_attention_out_sbh, "SBH");

  // Test BSND layout
  // Input: head_num = 8, input_layout = "BSND"
  //   query_shape_bsnd: [s0, s1, s3, s4]
  //   key_shape_bsnd: [s0, s1, s3, Symbol(10)]
  //   value_shape_bsnd: [s0, s1, s3, Symbol(10)]
  // Expected output:
  //   softmax_max: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_sum: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_out: [0, 0, 0, 0]
  //   attention_out: [s0, s1, s3, Symbol(10)]
  auto query_shape_bsnd = gert::SymbolShape({s0, s1, s3, s4});
  auto key_shape_bsnd = gert::SymbolShape({s0, s1, s3, Symbol(10)});
  auto value_shape_bsnd = gert::SymbolShape({s0, s1, s3, Symbol(10)});
  auto expected_softmax_shape_bsnd = gert::SymbolShape({s0, Symbol(head_num), s1, Symbol(8)});
  auto expected_attention_out_bsnd = gert::SymbolShape({s0, s1, s3, Symbol(10)});
  TestFlashAttentionScoreLayout(builder, query_shape_bsnd, key_shape_bsnd, value_shape_bsnd,
                                expected_softmax_shape_bsnd, expected_attention_out_bsnd, "BSND");

  // Test BNSD layout
  // Input: head_num = 8, input_layout = "BNSD"
  //   query_shape_bnsd: [s0, s3, s1, s4]
  //   key_shape_bnsd: [s0, s3, s1, Symbol(10)]
  //   value_shape_bnsd: [s0, s3, s1, Symbol(10)]
  // Expected output:
  //   softmax_max: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_sum: [s0, Symbol(head_num), s1, Symbol(8)]
  //   softmax_out: [0, 0, 0, 0]
  //   attention_out: [s0, s3, s1, Symbol(10)]
  auto query_shape_bnsd = gert::SymbolShape({s0, s3, s1, s4});
  auto key_shape_bnsd = gert::SymbolShape({s0, s3, s1, Symbol(10)});
  auto value_shape_bnsd = gert::SymbolShape({s0, s3, s1, Symbol(10)});
  auto expected_softmax_shape_bnsd = gert::SymbolShape({s0, Symbol(head_num), s1, Symbol(8)});
  auto expected_attention_out_bnsd = gert::SymbolShape({s0, s3, s1, Symbol(10)});
  TestFlashAttentionScoreLayout(builder, query_shape_bnsd, key_shape_bnsd, value_shape_bnsd,
                                expected_softmax_shape_bnsd, expected_attention_out_bnsd, "BNSD");

  // Test TND layout
  // Input: query/key/value shape = [s5, s3, s4], head_num = 8, input_layout = "TND"
  //   query_shape_tnd: [s5, s3, s4]
  //   key_shape_tnd: [s5, s3, Symbol(10)]
  //   value_shape_tnd: [s5, s3, Symbol(10)]
  // Expected output:
  //   softmax_max: [s5, Symbol(head_num), Symbol(8)]
  //   softmax_sum: [s5, Symbol(head_num), Symbol(8)]
  //   softmax_out: [0, 0, 0, 0]
  //   attention_out: [s5, s3, Symbol(10)]
  auto query_shape_tnd = gert::SymbolShape({s5, s3, s4});
  auto key_shape_tnd = gert::SymbolShape({s5, s3, Symbol(10)});
  auto value_shape_tnd = gert::SymbolShape({s5, s3, Symbol(10)});
  auto expected_softmax_shape_tnd = gert::SymbolShape({s5, Symbol(head_num), Symbol(8)});
  auto expected_attention_out_tnd = gert::SymbolShape({s5, s3, Symbol(10)});
  TestFlashAttentionScoreLayout(builder, query_shape_tnd, key_shape_tnd, value_shape_tnd, expected_softmax_shape_tnd,
                                expected_attention_out_tnd, "TND");

  // Test BSH layout with HIFLOAT8 dtype
  // Input: query/key/value shape = [s0, s1, s2], head_num = 8, input_layout = "BSH", input_dtype = DT_HIFLOAT8
  // Expected output:
  //   softmax_max: [s0, Symbol(head_num), s1, Symbol(1)]
  //   softmax_sum: [s0, Symbol(head_num), s1, Symbol(1)]
  //   softmax_out: [0, 0, 0, 0]
  //   attention_out: [s0, s1, s2]
  auto query_shape_hifloat8 = gert::SymbolShape({s0, s1, s2});
  auto key_shape_hifloat8 = gert::SymbolShape({s0, s1, s2});
  auto value_shape_hifloat8 = gert::SymbolShape({s0, s1, s2});
  auto expected_softmax_shape_hifloat8 = gert::SymbolShape({s0, Symbol(head_num), s1, Symbol(1)});
  auto expected_attention_out_hifloat8 = gert::SymbolShape({s0, s1, s2});
  TestFlashAttentionScoreLayout(builder, query_shape_hifloat8, key_shape_hifloat8, value_shape_hifloat8,
                                expected_softmax_shape_hifloat8, expected_attention_out_hifloat8, "BSH", DT_HIFLOAT8);
}

// Helper function to test FlashAttentionScore exception scenarios
void TestFlashAttentionScoreException(InferSymbolShapeContextTestBuilder &builder, const gert::SymbolShape &query_shape,
                                      const gert::SymbolShape &key_shape, const gert::SymbolShape &value_shape,
                                      int64_t head_num, const std::string &input_layout) {
  builder.Destroy();
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("scale_value");
  AttrUtils::SetFloat(op_desc, "scale_value", 1.00);
  op_desc->AppendIrAttrName("keep_prob");
  AttrUtils::SetFloat(op_desc, "keep_prob", 1.0);
  op_desc->AppendIrAttrName("pre_tokens");
  AttrUtils::SetInt(op_desc, "pre_tokens", 1);
  op_desc->AppendIrAttrName("next_tokens");
  AttrUtils::SetInt(op_desc, "next_tokens", 1);
  op_desc->AppendIrAttrName("head_num");
  op_desc->AppendIrAttrName("head_num");
  AttrUtils::SetInt(op_desc, "head_num", head_num);
  op_desc->AppendIrAttrName("input_layout");
  AttrUtils::SetStr(op_desc, "input_layout", input_layout);
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_FLOAT));
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc());

  auto infer_context = builder.AppendInputSymbolTensor(query_shape)
                           .AppendInputSymbolTensor(key_shape)
                           .AppendInputSymbolTensor(value_shape)
                           .OutputNum(4)
                           .Build();

  const auto func = GetInferFunc("FlashAttentionScore");
  ASSERT_TRUE(func != nullptr);
  ASSERT_EQ(func(infer_context), ge::GRAPH_FAILED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFlashAttentionScoreException) {
  InferSymbolShapeContextTestBuilder builder("FlashAttentionScore", "flashAttentionScore");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);

  // Create symbols for dimensions
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));   // batch size
  auto s1 = shape_env.CreateSymbol(32, MakeShared<InputShapeSource>(0, 1));  // sequence length
  auto s2 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 2));  // hidden dimension

  // Create head_num variable
  const int64_t head_num = 8;

  // Create input shapes
  auto query_shape = gert::SymbolShape({s0, s1, s2});
  auto key_shape = gert::SymbolShape({s0, s1, s2});
  auto value_shape = gert::SymbolShape({s0, s1, s2});

  // Test 1: Invalid input layout
  // Input: query/key/value shape = [s0, s1, s2], head_num = 8, input_layout = "INVALID_LAYOUT"
  // Expected output: GRAPH_FAILED
  TestFlashAttentionScoreException(builder, query_shape, key_shape, value_shape, head_num, "INVALID_LAYOUT");
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_NhwcFilterFormat) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_NHWC);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_DynamicGroupsGuardRoundTrip) {
  const auto func = GetInferFunc("Conv2D");
  ASSERT_NE(func, nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D_dynamic_groups");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto kernel_channels = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  const auto group_dim = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  const auto out_per_group = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(1, 0));
  const Expression input_channels = kernel_channels * group_dim;
  const Expression output_channels = group_dim * out_per_group;
  BuildConv2DInferContext(builder, {Symbol(2), Symbol(28), Symbol(28), input_channels},
                          {Symbol(3), Symbol(3), kernel_channels, output_channels}, {1, 1, 1, 1}, {0, 0, 0, 0},
                          {1, 1, 1, 1}, 1, FORMAT_NHWC, FORMAT_HWCN);
  const auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(infer_context->GetOutputSymbolShape(0)->GetDim(3), output_channels);

  const auto expect_roundtrip = [](const std::vector<SymbolCheckInfo> &guards) {
    for (const auto &guard : guards) {
      const auto serialized = guard.expr.Serialize();
      const auto deserialized = Expression::Deserialize(serialized.get());
      ASSERT_TRUE(deserialized.IsValid()) << serialized.get();
      EXPECT_EQ(std::string(deserialized.Serialize().get()), std::string(serialized.get()));
    }
  };
  EXPECT_FALSE(shape_env.GetAllSymbolAssertInfos().empty());
  expect_roundtrip(shape_env.GetAllSymbolAssertInfos());
  expect_roundtrip(shape_env.GetAllSymbolCheckInfos());
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_InvalidGroupsZero) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 0, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_GroupsDivisibleFail) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_InvalidDilations) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 0, 0, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_CutPads) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 2, 2, 1};
  std::vector<int64_t> pads = {0, 2, 0, 2};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_SamePaddingTailsPositive) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(48, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 2, 2, 1};
  std::vector<int64_t> pads = {-1, -1, -1, -1};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  AppendConv2DPaddingAttrs(builder.GetOrCreateOpDescPtr(), "SAME");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2DV2_SamePaddingPadNegative) {
  auto func = GetInferFunc("Conv2DV2");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2DV2", "conv2DV2");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(48, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 4, 4, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  auto infer_context =
      BuildConv2DV2InferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "SAME_UPPER");
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2DV2_ValidPadding) {
  auto func = GetInferFunc("Conv2DV2");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2DV2", "conv2DV2");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(48, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(112, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 2, 2, 1};
  std::vector<int64_t> pads = {-1, -1, -1, -1};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  auto infer_context =
      BuildConv2DV2InferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "VALID");
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2DV2_GroupsDivisibleFail) {
  auto func = GetInferFunc("Conv2DV2");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2DV2", "conv2DV2");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  auto infer_context =
      BuildConv2DV2InferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, "SPECIFIC");
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForConv2D_ZeroTensorIcKcZero) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2D");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(0, MakeShared<InputShapeSource>(0, 4));
  auto s4 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 5));
  auto s5 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 6));
  auto s6 = shape_env.CreateSymbol(0, MakeShared<InputShapeSource>(0, 7));
  auto s7 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 8));
  std::vector<int64_t> strides = {1, 1, 1, 1};
  std::vector<int64_t> pads = {0, 0, 0, 0};
  std::vector<int64_t> dilations = {1, 1, 1, 1};
  BuildConv2DInferContext(builder, {s0, s1, s2, s3}, {s4, s5, s6, s7}, strides, pads, dilations, 1, FORMAT_NHWC,
                          FORMAT_HWCN);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_NoArrow) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "ab,bc");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_DotInEquation) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "a.b,bc->ac");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_DotWithEllipsis) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "a...b.c,bc->ac");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_NonAlphaLabel) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "a1,bc->ac");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_InputPartsSizeMismatch) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, "ab->ab");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_EmptyInputPart) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1}), gert::SymbolShape({s1, s2})}, ",ab->ab");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_BothDuplicated) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1, s1}), gert::SymbolShape({s1, s2})}, "aab,bc->aac");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_EllipsisBroadcastEqualConst) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  BuildEinsumInferContext(
      builder, {gert::SymbolShape({Symbol(2), Symbol(3), s0}), gert::SymbolShape({Symbol(2), Symbol(3), s0})},
      "...a,...a->...a");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_EllipsisBroadcastNewDimOne) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  BuildEinsumInferContext(
      builder, {gert::SymbolShape({Symbol(2), Symbol(3), s0}), gert::SymbolShape({Symbol(1), Symbol(3), s0})},
      "...a,...a->...a");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_EllipsisBroadcastCurDimOne) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  BuildEinsumInferContext(
      builder, {gert::SymbolShape({Symbol(1), Symbol(3), s0}), gert::SymbolShape({Symbol(2), Symbol(3), s0})},
      "...a,...a->...a");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_EllipsisBroadcastFail) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  BuildEinsumInferContext(builder, {gert::SymbolShape({Symbol(3), s0}), gert::SymbolShape({Symbol(4), s0})},
                          "...a,...a->...a");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_MergeEqualDimConst) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, Symbol(3)}), gert::SymbolShape({Symbol(3), s2})},
                          "ab,bc->ac");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_DimMismatchWithoutEllipsis) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s1, s2}), gert::SymbolShape({s1, s2})}, "ab,bc->ac");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForEinsum_EllipsisWithPrefix) {
  auto func = GetInferFunc("Einsum");
  ASSERT_TRUE(func != nullptr);
  InferSymbolShapeContextTestBuilder builder("Einsum", "einsum");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 4));
  BuildEinsumInferContext(builder, {gert::SymbolShape({s0, s2, s1}), gert::SymbolShape({s1, s3})}, "a...b,bc->a...c");
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto out_shape = infer_context->GetOutputSymbolShape(0);
  ASSERT_EQ(out_shape->GetDimNum(), 3U);
  ASSERT_EQ(out_shape->GetDim(0), s0);
  ASSERT_EQ(out_shape->GetDim(2), s3);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForFlatten) {
  const auto func = GetInferFunc("Flatten");
  ASSERT_NE(func, nullptr);

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  const auto input_shape = gert::SymbolShape({s0, s1, s2});

  InferSymbolShapeContextTestBuilder builder("Flatten", "flatten");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetInt(op_desc, "axis", 1);
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0, s1 * s2}));

  builder.Destroy();
  op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetInt(op_desc, "axis", -1);
  infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0 * s1, s2}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForShape) {
  const auto func = GetInferFunc("Shape");
  ASSERT_NE(func, nullptr);

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("Shape", "shape");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(2)}));

  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape()).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(0)}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRmsNorm) {
  const auto func = GetInferFunc("RmsNorm");
  ASSERT_NE(func, nullptr);

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  const auto x_shape = gert::SymbolShape({s0, s1, s2});
  const auto gamma_shape = gert::SymbolShape({s2});

  InferSymbolShapeContextTestBuilder builder("RmsNorm", "rms_norm");
  auto infer_context =
      builder.AppendInputSymbolTensor(x_shape).AppendInputSymbolTensor(gamma_shape).OutputNum(2).Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({s0, s1, Symbol(1)}));

  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                      .AppendInputSymbolTensor(gert::SymbolShape({s1, s2}))
                      .OutputNum(2)
                      .Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({s0, Symbol(1), Symbol(1)}));
}

/**
 * 测试场景：AddRmsNorm 三输入、三输出的符号 Shape 推导。
 * 测试输入：x1 的符号 Shape 为 [B, S, H]，x2 的符号 Shape 与 x1 相同，gamma 的符号 Shape 为 [H]。
 * 期望输出：y 和 x 的符号 Shape 与 x1 一致，rstd 的符号 Shape 为 [B, S, 1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAddRmsNorm) {
  const auto func = GetInferFunc("AddRmsNorm");
  ASSERT_NE(func, nullptr);

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto x_shape = gert::SymbolShape({b, s, h});
  const auto gamma_shape = gert::SymbolShape({h});

  InferSymbolShapeContextTestBuilder builder("AddRmsNorm", "add_rms_norm");
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gamma_shape)
                           .OutputNum(3)
                           .Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({b, s, Symbol(1)}));
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(2), x_shape);

  builder.Destroy();
  infer_context = builder.AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(x_shape)
                      .AppendInputSymbolTensor(gert::SymbolShape({s, h}))
                      .OutputNum(3)
                      .Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({b, Symbol(1), Symbol(1)}));
}

/**
 * 测试场景：AddRmsNorm 的 gamma 秩大于 x1 秩时拒绝推导。
 * 测试输入：x1 的符号 Shape 为 [B, S]，gamma 的符号 Shape 为 [S, H]。
 * 期望输出：符号 Shape 推导返回失败状态。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAddRmsNormInvalidGammaRank) {
  const auto func = GetInferFunc("AddRmsNorm");
  ASSERT_NE(func, nullptr);

  InferSymbolShapeContextTestBuilder builder("AddRmsNorm", "add_rms_norm_invalid");
  const auto x_shape = gert::SymbolShape({Symbol(2), Symbol(4)});
  const auto gamma_shape = gert::SymbolShape({Symbol(4), Symbol(8), Symbol(16)});
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gamma_shape)
                           .OutputNum(3)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGroupedMatmul) {
  const auto func = GetInferFunc("GroupedMatmul");
  ASSERT_NE(func, nullptr);

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto m = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto k = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto n = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(1, 1));

  InferSymbolShapeContextTestBuilder builder("GroupedMatmul", "grouped_matmul");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("split_item");
  op_desc->AppendIrAttrName("dtype");
  op_desc->AppendIrAttrName("transpose_weight");
  op_desc->AppendIrAttrName("transpose_x");
  op_desc->AppendIrAttrName("group_type");
  op_desc->AppendIrAttrName("group_list_type");
  AttrUtils::SetInt(op_desc, "split_item", 3);
  AttrUtils::SetInt(op_desc, "dtype", 0);
  AttrUtils::SetBool(op_desc, "transpose_weight", false);
  AttrUtils::SetBool(op_desc, "transpose_x", false);
  AttrUtils::SetInt(op_desc, "group_type", -1);
  AttrUtils::SetInt(op_desc, "group_list_type", 0);
  op_desc->AppendIrInput("x", kIrInputDynamic);
  op_desc->AppendIrInput("weight", kIrInputDynamic);
  op_desc->AppendIrOutput("y", kIrOutputDynamic);
  op_desc->AddDynamicInputDesc("x", 1, true);
  op_desc->AddDynamicInputDesc("weight", 1, true);
  op_desc->AddDynamicOutputDesc("y", 1, true);

  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, m, k}))
                           .AppendInputSymbolTensor(gert::SymbolShape({k, n}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, m, n}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForApplyRotaryPosEmb) {
  const auto func = GetInferFunc("ApplyRotaryPosEmb");
  ASSERT_NE(func, nullptr);

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto nq = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto nk = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(1, 1));
  const auto s = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto query_shape = gert::SymbolShape({b, nq, s, Symbol(8)});
  const auto key_shape = gert::SymbolShape({b, nk, s, Symbol(8)});
  const auto rotary_shape = gert::SymbolShape({Symbol(1), Symbol(1), s, Symbol(4)});

  InferSymbolShapeContextTestBuilder builder("ApplyRotaryPosEmb", "apply_rotary_pos_emb");
  auto infer_context = builder.AppendInputSymbolTensor(query_shape)
                           .AppendInputSymbolTensor(key_shape)
                           .AppendInputSymbolTensor(rotary_shape)
                           .AppendInputSymbolTensor(rotary_shape)
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), query_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), key_shape);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTensorScatterUpdate) {
  const auto func = GetInferFunc("TensorScatterUpdate");
  ASSERT_NE(func, nullptr);

  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  const auto input_shape = gert::SymbolShape({s0, s1});
  InferSymbolShapeContextTestBuilder builder("TensorScatterUpdate", "tensor_scatter_update");
  auto infer_context = builder.AppendInputSymbolTensor(input_shape).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), input_shape);
}

// StridedSlice 符号索引符号性未知时按 hint 归一化：hint 可得则折叠并登记 guard
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceSymbolicIndexNegativeHint) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto dim = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 0));
  auto begin_sym = shape_env.CreateSymbol(-3, MakeShared<InputShapeSource>(1, 0));

  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_negative_index_hint");
  BuildStridedSliceInferContext(builder, {dim}, {begin_sym}, {Symbol(6)}, {Symbol(1)}, 0, 0, 0, 0, 0);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  // begin 归一化为 begin_sym + dim（hint=-3<0），输出维度 6-(begin_sym+dim)
  const auto out_dims = SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0));
  ASSERT_EQ(out_dims.size(), 1UL);
  // begin 归一化为 begin_sym + dim（hint=-3<0），end 常量 6 经上界比较折叠为 dim，
  // 输出维度 dim - (begin_sym + dim)
  EXPECT_EQ(out_dims[0].Compare(dim - (begin_sym + dim)), 0);
  // 折叠假设登记为运行时 guard
  const auto guards = shape_env.GetAllSymbolCheckInfos();
  bool has_begin_negative_guard = false;
  for (const auto &guard : guards) {
    const std::string guard_str(guard.expr.Str().get());
    if (guard_str.find(begin_sym.Str().get()) != std::string::npos) {
      has_begin_negative_guard = true;
    }
  }
  EXPECT_TRUE(has_begin_negative_guard);
}

// StridedSlice 符号索引超上界时按 hint clamp 到 upper
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForStridedSliceSymbolicIndexAboveUpperHintClamp) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto dim = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 0));
  auto begin_sym = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(1, 0));

  InferSymbolShapeContextTestBuilder builder("StridedSlice", "stridedslice_above_upper_hint");
  BuildStridedSliceInferContext(builder, {dim}, {begin_sym}, {Symbol(6)}, {Symbol(1)}, 0, 0, 0, 0, 0);
  auto infer_context = builder.Build();
  ASSERT_EQ(func(infer_context), SUCCESS);
  // begin(hint=10) > dim(hint=6)：按 hint clamp 到 upper=dim，输出维度 6-6=0
  ASSERT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol(0)}));
  // 符号性/下界/上界三处比较各登记一条 guard，上界那条同时含 dim 与 begin
  const auto guards = shape_env.GetAllSymbolCheckInfos();
  ASSERT_EQ(guards.size(), 3UL);
  bool has_above_upper_guard = false;
  for (const auto &guard : guards) {
    const std::string guard_str(guard.expr.Str().get());
    if (guard_str.find(dim.Str().get()) != std::string::npos &&
        guard_str.find(begin_sym.Str().get()) != std::string::npos) {
      has_above_upper_guard = true;
    }
  }
  EXPECT_TRUE(has_above_upper_guard);
}

// Reshape 的 -1 维度来自 hint 时保留符号商，并分别登记整除与 -1 分类 guard。
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReshapeMinusOneHintSymbolicQuotient) {
  auto func = GetInferFunc("Reshape");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto minus_one = shape_env.CreateSymbol(-1, MakeShared<InputShapeSource>(1, 0));

  InferSymbolShapeContextTestBuilder builder("Reshape", "reshape_minus_one_hint_guard");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  std::vector<Expression> symbol_value = {Symbol(2), minus_one};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*infer_context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol(2), (s0 * s1) / Symbol(2)}));
  EXPECT_TRUE(shape_env.HasSymbolAssertInfo(sym::Eq(sym::Mod(s0 * s1, Symbol(2)), kSymbolZero)));
  EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Eq(minus_one, Symbol(-1))));
}

// Reshape 含 -1 但总元素量不能被已知维度整除：回退 UNSUPPORTED（不产生分数维度）
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForReshapeNonDivisibleUnknownDim) {
  auto func = GetInferFunc("Reshape");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  auto minus_one = shape_env.CreateSymbol(-1, MakeShared<InputShapeSource>(1, 0));

  InferSymbolShapeContextTestBuilder builder("Reshape", "reshape_non_divisible");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  std::vector<Expression> symbol_value = {Symbol(4), minus_one};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  // 5*3=15 不能被 4 整除，无整数解，回退
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
  EXPECT_TRUE(shape_env.GetAllSymbolAssertInfos().empty());
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

// PadV2 与 Pad 的 paddings 布局一致（恒 contiguous，constant_values 不影响 shape），复用 Pad 推导
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForPadV2) {
  auto func = GetInferFunc("PadV2");
  ASSERT_TRUE(func != nullptr);

  InferSymbolShapeContextTestBuilder builder("PadV2", "padv2");
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));

  auto input_shape = gert::SymbolShape({s0, s1, s2});
  auto paddings_shape = gert::SymbolShape({ge::Symbol(3), ge::Symbol(2)});
  auto paddings = std::vector<Expression>{Symbol(1), Symbol(2), Symbol(2), Symbol(1), Symbol(3), Symbol(3)};
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(paddings_shape, true, &paddings)
                           .OutputNum(1)
                           .Build();

  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  auto expect_shape = gert::SymbolShape(
      {s0 + ge::Symbol(1) + ge::Symbol(2), s1 + ge::Symbol(2) + ge::Symbol(1), s2 + ge::Symbol(3) + ge::Symbol(3)});
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForArgMaxV2NonIntegerDim) {
  const auto func = GetInferFunc("ArgMaxV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto x_shape = gert::SymbolShape({b, s});
  const std::vector<Expression> dimension_value = {Symbol(1.1)};

  InferSymbolShapeContextTestBuilder builder("ArgMaxV2", "arg_max_v2_non_integer_dim");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc("x", GeTensorDesc());
  op_desc->AddInputDesc("dimension", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  op_desc->AppendIrAttrName("dtype");
  ge::AttrUtils::SetInt(op_desc, "dtype", DT_INT64);
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({}), true, &dimension_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAsStridedNonIntegerSize) {
  const auto func = GetInferFunc("AsStrided");
  ASSERT_NE(func, nullptr);
  const std::vector<Expression> size_value = {Symbol(1.1), Symbol(3), Symbol(4)};
  const std::vector<Expression> stride_value = {Symbol(12), Symbol(4), Symbol(1)};
  const std::vector<Expression> offset_value = {Symbol(0)};
  InferSymbolShapeContextTestBuilder builder("AsStrided", "as_strided_non_integer_size");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(2), Symbol(3), Symbol(4)}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(3)}), true, &size_value)
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(3)}), true, &stride_value)
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &offset_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTransposeNonIntegerPerm) {
  auto func = GetInferFunc("Transpose");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("Transpose", "transpose_non_integer_perm");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("_inserted_by_fe");
  AttrUtils::SetInt(op_desc, "_inserted_by_fe", 0);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  std::vector<Expression> symbol_value = {Symbol(1.1), Symbol(0), Symbol(2)};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTransposeUnsupportedDtype) {
  auto func = GetInferFunc("Transpose");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 2));
  auto s2 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("Transpose", "transpose_unsupported_dtype");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("_inserted_by_fe");
  AttrUtils::SetInt(op_desc, "_inserted_by_fe", 0);
  op_desc->AddInputDesc(GeTensorDesc());
  op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT16));
  std::vector<Expression> symbol_value = {Symbol(1), Symbol(0), Symbol(2)};
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &symbol_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRFFTZeroLength) {
  const auto func = GetInferFunc("RFFT");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto n = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto input_shape = gert::SymbolShape({b, n});
  const std::vector<Expression> fft_length = {Symbol(0)};
  InferSymbolShapeContextTestBuilder builder("RFFT", "rfft_zero_length");
  auto infer_context = builder.AppendInputSymbolTensor(input_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &fft_length)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, Symbol(0)}));
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRFFTNonIntegerLength) {
  const auto func = GetInferFunc("RFFT");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto n = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const std::vector<Expression> fft_length = {Symbol(1.1)};
  InferSymbolShapeContextTestBuilder builder("RFFT", "rfft_non_integer_length");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, n}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &fft_length)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForLayerNormV4NonIntegerNormShapeDim) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto s2 = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("LayerNormV4", "layernormv4_non_integer_norm_dim");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1.1)}))
                           .OutputNum(3)
                           .Build();
  auto func = GetInferFunc("LayerNormV4");
  ASSERT_NE(func, nullptr);
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiagV2NonIntegerK) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  auto batch = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  auto diag_len = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto diagonal_shape = gert::SymbolShape({batch, diag_len});
  RunMatrixDiagV2InferSymbolShapeTest(diagonal_shape, {Symbol(1.1)}, nullptr, nullptr, gert::SymbolShape(),
                                      ge::UNSUPPORTED);
  RunMatrixDiagV2InferSymbolShapeTest(diagonal_shape, {Symbol(0), Symbol(1.1)}, nullptr, nullptr, gert::SymbolShape(),
                                      ge::UNSUPPORTED);
}

/**
 * 测试场景：TopKD（TopKV2 换型，k 转 attr 0、dim 为 attr 2）按属性推导双输出符号 Shape。
 * 测试输入：x 的符号 Shape 为 [s0,s1,s2,s3]，k=2，dim=2，输入 1 为 assist_seq 不参与推导。
 * 期望输出：values/indices 的符号 Shape 均为 [s0,s1,2,s3]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTopKD) {
  const auto func = GetInferFunc("TopKD");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  const auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("TopKD", "topkd");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("k");
  AttrUtils::SetInt(op_desc, "k", 2);
  op_desc->AppendIrAttrName("sorted");
  AttrUtils::SetBool(op_desc, "sorted", true);
  op_desc->AppendIrAttrName("dim");
  AttrUtils::SetInt(op_desc, "dim", 2);
  op_desc->AppendIrAttrName("largest");
  AttrUtils::SetBool(op_desc, "largest", true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2, s3}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s2}))
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expect_shape = gert::SymbolShape({s0, s1, Symbol(2), s3});
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);
}

/**
 * 测试场景：TopKD 负 dim 归一化。
 * 测试输入：x 的符号 Shape 为 [s0,s1]，k=1，dim=-1。
 * 期望输出：values/indices 的符号 Shape 均为 [s0,1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTopKDNegativeDim) {
  const auto func = GetInferFunc("TopKD");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("TopKD", "topkd_neg_dim");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("k");
  AttrUtils::SetInt(op_desc, "k", 1);
  op_desc->AppendIrAttrName("sorted");
  AttrUtils::SetBool(op_desc, "sorted", true);
  op_desc->AppendIrAttrName("dim");
  AttrUtils::SetInt(op_desc, "dim", -1);
  op_desc->AppendIrAttrName("largest");
  AttrUtils::SetBool(op_desc, "largest", true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s1}))
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expect_shape = gert::SymbolShape({s0, Symbol(1)});
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);
}

/**
 * 测试场景：TopKV2D（TopKV2 换型，新增 assist_seq 输入 2，dim 仍为 attr 1）复用 TopKV2 推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1,s2,s3]，k 输入值为 2，dim=2。
 * 期望输出：values/indices 的符号 Shape 均为 [s0,s1,2,s3]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTopKV2D) {
  const auto func = GetInferFunc("TopKV2D");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  const auto s3 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 3));
  const auto k_value = std::vector<ge::Expression>{Symbol(2)};
  InferSymbolShapeContextTestBuilder builder("TopKV2D", "topkv2d");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("sorted");
  AttrUtils::SetBool(op_desc, "sorted", true);
  op_desc->AppendIrAttrName("dim");
  AttrUtils::SetInt(op_desc, "dim", 2);
  op_desc->AppendIrAttrName("largest");
  AttrUtils::SetBool(op_desc, "largest", true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1, s2, s3}))
                           .AppendInputSymbolTensor(gert::SymbolShape(), true, &k_value)
                           .AppendInputSymbolTensor(gert::SymbolShape({s2}))
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  const auto expect_shape = gert::SymbolShape({s0, s1, Symbol(2), s3});
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), expect_shape);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), expect_shape);
}

/**
 * 测试场景：CumsumD/ReverseV2D/BucketizeV2/GeluV2/SoftplusV2/Relu6/Relu6D/RotaryPositionEmbedding
 * 均为 ElementWise 透传（y=x），axis/scale/approximate 等属性不参与 shape。
 * 测试输入：x 的符号 Shape 为 [B,S,H]。
 * 期望输出：y 的符号 Shape 为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForElementWiseVariants) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto x_shape = gert::SymbolShape({b, s, h});
  const std::vector<std::pair<const char_t *, std::vector<const char_t *>>> elemwise_variants = {
      {"CumsumD", {"axis"}},
      {"ReverseV2D", {"axis"}},
      {"BucketizeV2", {}},
      {"GeluV2", {"approximate"}},
      {"SoftplusV2", {"beta", "threshold"}},
      {"Relu6", {}},
      {"Relu6D", {"scale"}},
      {"RotaryPositionEmbedding", {"mode"}},
  };
  for (const auto &variant : elemwise_variants) {
    const auto func = GetInferFunc(variant.first);
    ASSERT_NE(func, nullptr) << variant.first;
    InferSymbolShapeContextTestBuilder builder(variant.first, variant.first);
    auto op_desc = builder.GetOrCreateOpDescPtr();
    for (const auto *attr_name : variant.second) {
      op_desc->AppendIrAttrName(attr_name);
      AttrUtils::SetInt(op_desc, attr_name, 1);
    }
    auto infer_context = builder.AppendInputSymbolTensor(x_shape).OutputNum(1).Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS) << variant.first;
    EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape) << variant.first;
  }
}

/**
 * 测试场景：ScatterSub 与 ScatterAdd 同构（ElementWise，y=var 输入 0）。
 * 测试输入：var 的符号 Shape 为 [B,S]。
 * 期望输出：y 的符号 Shape 为 [B,S]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForScatterSub) {
  const auto func = GetInferFunc("ScatterSub");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("ScatterSub", "scatter_sub");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s}))
                           .AppendInputSymbolTensor(gert::SymbolShape({b, s}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s}));
}

/**
 * 测试场景：AxpyV2 与 Axpy 同构（alpha 由 attr 转为输入 2，shape 仅广播输入 0/1）。
 * 测试输入：x1 的符号 Shape 为 [B,S,H]，x2 的符号 Shape 为 [1,S,H]。
 * 期望输出：y 的符号 Shape 为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForAxpyV2) {
  const auto func = GetInferFunc("AxpyV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("AxpyV2", "axpy_v2");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), s, h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s, h}));
}

/**
 * 测试场景：ClipByValueV2 与 ClipByValue 同构（三路广播）。
 * 测试输入：x/clip_value_min/clip_value_max 的符号 Shape 分别为 [B,S,H]、[H]、[1,S,H]。
 * 期望输出：y 的符号 Shape 为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForClipByValueV2) {
  const auto func = GetInferFunc("ClipByValueV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("ClipByValueV2", "clip_by_value_v2");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), s, h}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s, h}));
}

/**
 * 测试场景：GatherElementsV2 与 GatherElements 同构（y=index 输入 1 的符号 Shape）。
 * 测试输入：x 的符号 Shape 为 [B,S]，index 的符号 Shape 为 [B,N]。
 * 期望输出：y 的符号 Shape 为 [B,N]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGatherElementsV2) {
  const auto func = GetInferFunc("GatherElementsV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto n = shape_env.CreateSymbol(6, MakeShared<InputShapeSource>(1, 0));
  InferSymbolShapeContextTestBuilder builder("GatherElementsV2", "gather_elements_v2");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s}))
                           .AppendInputSymbolTensor(gert::SymbolShape({b, n}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, n}));
}

/**
 * 测试场景：TransposeV2 与 Transpose 同构（perm 为输入 1 的常量值）。
 * 测试输入：x 的符号 Shape 为 [B,S,H]，perm 输入值为 [2,0,1]。
 * 期望输出：y 的符号 Shape 为 [H,B,S]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForTransposeV2) {
  const auto func = GetInferFunc("TransposeV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const std::vector<Expression> perm_value = {Symbol(2), Symbol(0), Symbol(1)};
  InferSymbolShapeContextTestBuilder builder("TransposeV2", "transpose_v2");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AddInputDesc("x", GeTensorDesc());
  op_desc->AddInputDesc("perm", GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(3)}), true, &perm_value)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({h, b, s}));
}

/**
 * 测试场景：MaxPoolExt2 与 MaxPool 属性布局完全一致，复用同一推导。
 * 测试输入：x 的符号 Shape 为 [N,H,W,C]，ksize/strides=[1,2,2,1]，padding=VALID，data_format=NHWC。
 * 期望输出：y 的符号 Shape 为 [N,Floor((H-2+2)/2),Floor((W-2+2)/2),C]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMaxPoolExt2) {
  const auto func = GetInferFunc("MaxPoolExt2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto w = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 2));
  const auto c = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("MaxPoolExt2", "max_pool_ext2");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("ksize");
  op_desc->AppendIrAttrName("strides");
  op_desc->AppendIrAttrName("padding");
  op_desc->AppendIrAttrName("data_format");
  ge::AttrUtils::SetListInt(op_desc, "ksize", {1, 2, 2, 1});
  ge::AttrUtils::SetListInt(op_desc, "strides", {1, 2, 2, 1});
  ge::AttrUtils::SetStr(op_desc, "padding", "VALID");
  ge::AttrUtils::SetStr(op_desc, "data_format", "NHWC");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, h, w, c})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0),
            gert::SymbolShape({n, sym::Floor((h - Symbol(2) + Symbol(2)) / Symbol(2)),
                               sym::Floor((w - Symbol(2) + Symbol(2)) / Symbol(2)), c}));
}

/**
 * 测试场景：MatrixDiagD 复用 MatrixDiag 推导（仅读输入 0，assist 同 shape 不参与）。
 * 测试输入：x 的符号 Shape 为 [s0]。
 * 期望输出：y 的符号 Shape 为 [s0,s0]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMatrixDiagD) {
  const auto func = GetInferFunc("MatrixDiagD");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  InferSymbolShapeContextTestBuilder builder("MatrixDiagD", "matrix_diag_d");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s0}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0, s0}));
}

/**
 * 测试场景：GatherV2D（axis 由输入转 attr 0）按 attr 推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]，indices 的符号 Shape 为 [s2,s2]，axis=1。
 * 期望输出：y 的符号 Shape 为 [s0,s2]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForGatherV2D) {
  const auto func = GetInferFunc("GatherV2D");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));
  InferSymbolShapeContextTestBuilder builder("GatherV2D", "gather_v2_d");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("axis");
  AttrUtils::SetInt(op_desc, "axis", 1);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s2, s2}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0, s2, s2}));
}

/**
 * 测试场景：ExpandD（目标 shape 由输入转 attr 0 的 ListInt）按常量目标维展开。
 * 测试输入：x 的符号 Shape 为 [1,s1]，shape=[2,2]。
 * 期望输出：y 的符号 Shape 为 [2,2]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForExpandD) {
  const auto func = GetInferFunc("ExpandD");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("ExpandD", "expand_d");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("shape");
  AttrUtils::SetListInt(op_desc, "shape", {2, 2});
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), s1})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(2), Symbol(2)}));
}

/**
 * 测试场景：PadV3D（paddings 由输入转 attr 0，paddings_contiguous 为 attr 3）按常量补元推导。
 * 测试输入：x 的符号 Shape 为 [s0,s1]，paddings=[1,1,2,2]，paddings_contiguous=true。
 * 期望输出：y 的符号 Shape 为 [s0+2,s1+4]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForPadV3D) {
  const auto func = GetInferFunc("PadV3D");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("PadV3D", "pad_v3_d");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("paddings");
  AttrUtils::SetListInt(op_desc, "paddings", {1, 1, 2, 2});
  op_desc->AppendIrAttrName("constant_values");
  AttrUtils::SetFloat(op_desc, "constant_values", 0.0f);
  op_desc->AppendIrAttrName("mode");
  AttrUtils::SetStr(op_desc, "mode", "constant");
  op_desc->AppendIrAttrName("paddings_contiguous");
  AttrUtils::SetBool(op_desc, "paddings_contiguous", true);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({s0 + Symbol(2), s1 + Symbol(4)}));
}

/**
 * 测试场景：UnsortedSegmentSumD（num_segments 由输入转 attr 0）按属性推导。
 * 测试输入：x 的符号 Shape 为 [4,s1]，segment_ids 的符号 Shape 为 [4]，num_segments=3。
 * 期望输出：y 的符号 Shape 为 [3,s1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForUnsortedSegmentSumD) {
  const auto func = GetInferFunc("UnsortedSegmentSumD");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("UnsortedSegmentSumD", "unsorted_segment_sum_d");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("num_segments");
  AttrUtils::SetInt(op_desc, "num_segments", 3);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(4), s1}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(4)}))
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(3), s1}));
}

/**
 * 测试场景：RandomUniformIntV2/RandomStandardNormalV2/TruncatedNormalV2（V2 换型新增 offset 输出 [1]）。
 * 测试输入：shape 输入的符号值为 [2,3]。
 * 期望输出：y 的符号 Shape 为 [2,3]，offset 的符号 Shape 为 [1]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRandomV2Variants) {
  const std::vector<const char_t *> random_variants = {"RandomUniformIntV2", "RandomStandardNormalV2",
                                                       "TruncatedNormalV2"};
  const std::vector<Expression> shape_value = {Symbol(2), Symbol(3)};
  for (const auto *op_type : random_variants) {
    const auto func = GetInferFunc(op_type);
    ASSERT_NE(func, nullptr) << op_type;
    InferSymbolShapeContextTestBuilder builder(op_type, op_type);
    auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(2)}), true, &shape_value)
                             .AppendInputSymbolTensor(gert::SymbolShape({}))
                             .AppendInputSymbolTensor(gert::SymbolShape({}))
                             .AppendInputSymbolTensor(gert::SymbolShape({}))
                             .OutputNum(2)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS) << op_type;
    EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({Symbol(2), Symbol(3)})) << op_type;
    EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({Symbol(1)})) << op_type;
  }
}

/**
 * 测试场景：ArgMaxD（HardMax 换型，dimension 由输入转 attr 0）按属性去维推导。
 * 测试输入：x 的符号 Shape 为 [b,s,h]，dimension=1；负维度 dimension=-1 场景。
 * 期望输出：y 的符号 Shape 为 [b,h] / [b,s]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForArgMaxD) {
  const auto func = GetInferFunc("ArgMaxD");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("ArgMaxD", "arg_max_d");
  auto op_desc = builder.GetOrCreateOpDescPtr();
  op_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(op_desc, "dimension", 1);
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h})).OutputNum(1).Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, h}));

  InferSymbolShapeContextTestBuilder neg_builder("ArgMaxD", "arg_max_d_neg");
  auto neg_desc = neg_builder.GetOrCreateOpDescPtr();
  neg_desc->AppendIrAttrName("dimension");
  AttrUtils::SetInt(neg_desc, "dimension", -1);
  auto neg_context = neg_builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h})).OutputNum(1).Build();
  ASSERT_EQ(func(neg_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*neg_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s}));
}

/**
 * 测试场景：BNTrainingUpdateV2（TF BNTrainingUpdate 换型，3 输出）。
 * 测试输入：x 的符号 Shape 为 [N,C,H,W]，scale 的符号 Shape 为 [C]。
 * 期望输出：y 的符号 Shape 为 [N,C,H,W]，batch_mean/batch_variance 的符号 Shape 为 [C]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForBNTrainingUpdateV2) {
  const auto func = GetInferFunc("BNTrainingUpdateV2");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto c = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto w = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 3));
  InferSymbolShapeContextTestBuilder builder("BNTrainingUpdateV2", "bn_training_update_v2");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({n, c, h, w}))
                           .AppendInputSymbolTensor(gert::SymbolShape({c}))
                           .AppendInputSymbolTensor(gert::SymbolShape({c}))
                           .AppendInputSymbolTensor(gert::SymbolShape({c}))
                           .AppendInputSymbolTensor(gert::SymbolShape({c}))
                           .OutputNum(3)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({n, c, h, w}));
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({c}));
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(2), gert::SymbolShape({c}));
}

/**
 * 测试场景：MaximumGrad/MinimumGrad 双输出均为 broadcast(x1, x2)。
 * 测试输入：x1 的符号 Shape 为 [B,S,H]，x2 的符号 Shape 为 [1,S,H]。
 * 期望输出：y1/y2 的符号 Shape 均为 [B,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForMaximumMinimumGrad) {
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  for (const auto *op_type : {"MaximumGrad", "MinimumGrad"}) {
    const auto func = GetInferFunc(op_type);
    ASSERT_NE(func, nullptr) << op_type;
    InferSymbolShapeContextTestBuilder builder(op_type, op_type);
    auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h}))
                             .AppendInputSymbolTensor(gert::SymbolShape({b, s, h}))
                             .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), s, h}))
                             .OutputNum(2)
                             .Build();
    ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS) << op_type;
    EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s, h})) << op_type;
    EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({b, s, h})) << op_type;
  }
}

/**
 * 测试场景：RotaryPositionEmbeddingGrad 三输出分别透传 dy/cos/sin。
 * 测试输入：dy 的符号 Shape 为 [B,S,H]，cos/sin 的符号 Shape 均为 [1,S,H]。
 * 期望输出：dx 的符号 Shape 为 [B,S,H]，dcos/dsin 的符号 Shape 均为 [1,S,H]。
 */
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRotaryPositionEmbeddingGrad) {
  const auto func = GetInferFunc("RotaryPositionEmbeddingGrad");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  const auto h = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  InferSymbolShapeContextTestBuilder builder("RotaryPositionEmbeddingGrad", "rope_grad");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({b, s, h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), s, h}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), s, h}))
                           .OutputNum(3)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(0), gert::SymbolShape({b, s, h}));
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({Symbol(1), s, h}));
  EXPECT_EQ(*infer_context->GetOutputSymbolShape(2), gert::SymbolShape({Symbol(1), s, h}));
}

// InplaceAddRmsNorm 动态 Shape：输出 x1/x2 与输入 x1 同 Shape，rstd 末尾 gamma 秩个维度置 1
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForInplaceAddRmsNorm) {
  auto func = GetInferFunc("InplaceAddRmsNorm");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 2));
  const auto x1_shape = gert::SymbolShape({s0, s1, s2});
  InferSymbolShapeContextTestBuilder builder("InplaceAddRmsNorm", "inplace_add_rms_norm");
  auto infer_context = builder.AppendInputSymbolTensor(x1_shape)
                           .AppendInputSymbolTensor(x1_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({s2}))
                           .OutputNum(3)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), x1_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({s0, s1, ge::Symbol(1)}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), x1_shape);
  EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), 0);
}

// InplaceAddRmsNorm 静态 Shape：不引入额外 Guard
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForInplaceAddRmsNormStatic) {
  auto func = GetInferFunc("InplaceAddRmsNorm");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto x1_shape = gert::SymbolShape({ge::Symbol(2), ge::Symbol(3), ge::Symbol(4)});
  InferSymbolShapeContextTestBuilder builder("InplaceAddRmsNorm", "inplace_add_rms_norm_static");
  auto infer_context = builder.AppendInputSymbolTensor(x1_shape)
                           .AppendInputSymbolTensor(x1_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({ge::Symbol(4)}))
                           .OutputNum(3)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), x1_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), gert::SymbolShape({ge::Symbol(2), ge::Symbol(3), ge::Symbol(1)}));
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(2), x1_shape);
  EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), 0);
}

// InplaceAddRmsNorm gamma 秩大于 x1 秩：违反算子约束
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForInplaceAddRmsNormGammaRankExceed) {
  auto func = GetInferFunc("InplaceAddRmsNorm");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  InferSymbolShapeContextTestBuilder builder("InplaceAddRmsNorm", "inplace_add_rms_norm_gamma_rank_exceed");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s0}))
                           .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .OutputNum(3)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::PARAM_INVALID);
}

// InplaceAddRmsNorm 输入符号缺失：按未提供降级
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForInplaceAddRmsNormInputSymbolMissing) {
  auto func = GetInferFunc("InplaceAddRmsNorm");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  InferSymbolShapeContextTestBuilder builder("InplaceAddRmsNorm", "inplace_add_rms_norm_input_missing");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0})).OutputNum(3).Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

// RotaryMul：输出 y 与输入 x 同 Shape
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForRotaryMul) {
  auto func = GetInferFunc("RotaryMul");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(1040, MakeShared<InputShapeSource>(0, 2));
  const auto s3 = shape_env.CreateSymbol(64, MakeShared<InputShapeSource>(0, 3));
  const auto x_shape = gert::SymbolShape({s0, s1, s2, s3});
  const auto r_shape = gert::SymbolShape({s0, s1, ge::Symbol(1), s3});
  InferSymbolShapeContextTestBuilder builder("RotaryMul", "rotary_mul");
  auto infer_context = builder.AppendInputSymbolTensor(x_shape)
                           .AppendInputSymbolTensor(r_shape)
                           .AppendInputSymbolTensor(r_shape)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), x_shape);
  EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), 0);
}

// ChunkGatedDeltaRule：out 与 value 同 Shape，final_state 与 initial_state 同 Shape
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForChunkGatedDeltaRule) {
  auto func = GetInferFunc("ChunkGatedDeltaRule");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(1040, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(2048, MakeShared<InputShapeSource>(0, 2));
  const auto qkv_shape = gert::SymbolShape({s0, s1, s2});
  const auto beta_shape = gert::SymbolShape({s0, s1});
  const auto initial_state_shape = gert::SymbolShape({ge::Symbol(1), ge::Symbol(16), ge::Symbol(128), ge::Symbol(128)});
  InferSymbolShapeContextTestBuilder builder("ChunkGatedDeltaRule", "chunk_gated_delta_rule");
  auto infer_context = builder.AppendInputSymbolTensor(qkv_shape)
                           .AppendInputSymbolTensor(qkv_shape)
                           .AppendInputSymbolTensor(qkv_shape)
                           .AppendInputSymbolTensor(beta_shape)
                           .AppendInputSymbolTensor(initial_state_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({ge::Symbol(1)}))
                           .AppendInputSymbolTensor(beta_shape)
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::GRAPH_SUCCESS);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(0), qkv_shape);
  ASSERT_EQ(*infer_context->GetOutputSymbolShape(1), initial_state_shape);
  EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), 0);
}

// ChunkGatedDeltaRule initial_state 符号缺失：按未提供降级
TEST_F(SymbolicShapeInferFuncUT, InferSymbolicShapeForChunkGatedDeltaRuleStateMissing) {
  auto func = GetInferFunc("ChunkGatedDeltaRule");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(1040, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(2048, MakeShared<InputShapeSource>(0, 2));
  const auto qkv_shape = gert::SymbolShape({s0, s1, s2});
  InferSymbolShapeContextTestBuilder builder("ChunkGatedDeltaRule", "chunk_gated_delta_rule_state_missing");
  auto infer_context = builder.AppendInputSymbolTensor(qkv_shape)
                           .AppendInputSymbolTensor(qkv_shape)
                           .AppendInputSymbolTensor(qkv_shape)
                           .AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                           .OutputNum(2)
                           .Build();
  ASSERT_EQ(func(infer_context), ge::UNSUPPORTED);
}

namespace {
std::vector<std::string> CollectGuardStrings(const ShapeEnvAttr &shape_env) {
  std::vector<std::string> res;
  for (const auto &info : shape_env.GetAllSymbolCheckInfos()) {
    res.emplace_back(info.expr.Str().get());
  }
  return res;
}

std::vector<std::string> CollectAssertStrings(const ShapeEnvAttr &shape_env) {
  std::vector<std::string> res;
  for (const auto &info : shape_env.GetAllSymbolAssertInfos()) {
    res.emplace_back(info.expr.Str().get());
  }
  return res;
}

bool HasSubstr(const std::vector<std::string> &items, const std::string &needle) {
  for (const auto &item : items) {
    if (item.find(needle) != std::string::npos) {
      return true;
    }
  }
  return false;
}
}  // namespace

TEST_F(SymbolicShapeInferFuncUT, GuardGen_BroadcastNoSpuriousNeAndStaticOneZeroGuard) {
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 0));
    const auto s1 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(1, 0));
    std::vector<Expression> out;
    ASSERT_EQ(SymbolicInferUtil::Broadcast({{s0}, {s1}}, out), SUCCESS);
    ASSERT_EQ(out.size(), 1U);
    EXPECT_EQ(out[0], s0);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_EQ(guards.size(), 1U);
    EXPECT_FALSE(HasSubstr(guards, "ExpectNe"));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(1, 0));
    std::vector<Expression> out;
    ASSERT_EQ(SymbolicInferUtil::Broadcast({{Symbol(1)}, {s0}}, out), SUCCESS);
    ASSERT_EQ(out.size(), 1U);
    EXPECT_EQ(out[0], s0);
    EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 0));
    std::vector<Expression> out;
    ASSERT_EQ(SymbolicInferUtil::Broadcast({{s0}, {Symbol(1)}}, out), SUCCESS);
    ASSERT_EQ(out.size(), 1U);
    EXPECT_EQ(out[0], s0);
    EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
  }
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_ExpandNoSpuriousNeWhenDimsEqual) {
  auto func = GetInferFunc("Expand");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(1, 0));
  const std::vector<Expression> target_vals = {s1};
  InferSymbolShapeContextTestBuilder builder("Expand", "expand_eq");
  auto infer_context = builder.AppendInputSymbolTensor(gert::SymbolShape({s0}))
                           .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &target_vals)
                           .OutputNum(1)
                           .Build();
  ASSERT_EQ(func(infer_context), GRAPH_SUCCESS);
  const auto guards = CollectGuardStrings(shape_env);
  EXPECT_EQ(guards.size(), 1U);
  EXPECT_FALSE(HasSubstr(guards, "ExpectNe"));
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_BatchMatMulV2AndEinsumNoSpuriousNe) {
  {
    auto func = GetInferFunc("BatchMatMulV2");
    ASSERT_NE(func, nullptr);
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 0));
    const auto s1 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(1, 0));
    InferSymbolShapeContextTestBuilder builder("BatchMatMulV2", "bmm_bcast");
    auto op_desc = builder.GetOrCreateOpDescPtr();
    op_desc->AppendIrAttrName("adj_x1");
    op_desc->AppendIrAttrName("adj_x2");
    AttrUtils::SetBool(op_desc, "adj_x1", false);
    AttrUtils::SetBool(op_desc, "adj_x2", false);
    auto ctx = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, Symbol(4), Symbol(8)}))
                   .AppendInputSymbolTensor(gert::SymbolShape({s1, Symbol(8), Symbol(16)}))
                   .OutputNum(1)
                   .Build();
    ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_EQ(guards.size(), 1U);
    EXPECT_FALSE(HasSubstr(guards, "ExpectNe"));
  }
  {
    auto func = GetInferFunc("Einsum");
    ASSERT_NE(func, nullptr);
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 0));
    const auto s1 = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(1, 0));
    InferSymbolShapeContextTestBuilder builder("Einsum", "einsum_bcast");
    BuildEinsumInferContext(
        builder, {gert::SymbolShape({s0, Symbol(4), Symbol(8)}), gert::SymbolShape({s1, Symbol(8), Symbol(16)})},
        "...ab,...bc->...ac");
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_EQ(guards.size(), 1U);
    EXPECT_FALSE(HasSubstr(guards, "ExpectNe"));
  }
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_ApplyRotaryPosEmbPartialRotaryNoSpuriousNe) {
  auto func = GetInferFunc("ApplyRotaryPosEmb");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
  const auto s = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto d = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 3));
  const auto rd = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(2, 3));
  InferSymbolShapeContextTestBuilder builder("ApplyRotaryPosEmb", "rope_partial");
  auto ctx = builder.AppendInputSymbolTensor(gert::SymbolShape({b, Symbol(4), s, d}))
                 .AppendInputSymbolTensor(gert::SymbolShape({b, Symbol(4), s, d}))
                 .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), Symbol(1), s, rd}))
                 .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1), Symbol(1), s, rd}))
                 .OutputNum(2)
                 .Build();
  ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
  const auto guards = CollectGuardStrings(shape_env);
  EXPECT_FALSE(HasSubstr(guards, "ExpectNe"));
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_Conv2DSameAndZeroTensorNoRedundantGuards) {
  auto func = GetInferFunc("Conv2D");
  ASSERT_NE(func, nullptr);
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    const auto h = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 1));
    const auto w = shape_env.CreateSymbol(28, MakeShared<InputShapeSource>(0, 2));
    InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2d_same");
    BuildConv2DInferContext(builder, {n, h, w, Symbol(3)}, {Symbol(3), Symbol(3), Symbol(3), Symbol(16)}, {1, 2, 2, 1},
                            {0, 0, 0, 0}, {1, 1, 1, 1}, 1, FORMAT_NHWC, FORMAT_HWCN);
    AppendConv2DPaddingAttrs(builder.GetOrCreateOpDescPtr(), "SAME");
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
    const auto *out = ctx->GetOutputSymbolShape(0);
    ASSERT_NE(out, nullptr);
    EXPECT_EQ(out->GetDim(1), sym::Ceiling(h / Symbol(2)));
    EXPECT_EQ(out->GetDim(2), sym::Ceiling(w / Symbol(2)));
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(HasSubstr(guards, "Mod"));
    EXPECT_FALSE(HasSubstr(guards, "ExpectNe(1,"));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto n = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    const auto c = shape_env.CreateSymbol(0, MakeShared<InputShapeSource>(0, 3));
    InferSymbolShapeContextTestBuilder builder("Conv2D", "conv2d_zero_tensor");
    BuildConv2DInferContext(builder, {n, Symbol(28), Symbol(28), c}, {Symbol(3), Symbol(3), c, Symbol(16)},
                            {1, 1, 1, 1}, {0, 0, 0, 0}, {1, 1, 1, 1}, 1, FORMAT_NHWC, FORMAT_HWCN);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(std::find(guards.begin(), guards.end(), "ExpectNe(0, s0)") != guards.end());
  }
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_RangeAllowsEmptyWithoutPinningZero) {
  auto func = GetInferFunc("Range");
  ASSERT_NE(func, nullptr);
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(0, MakeShared<InputShapeSource>(0, 0));
    const std::vector<Expression> start_val = {Symbol(0)};
    const std::vector<Expression> limit_val = {s0};
    const std::vector<Expression> delta_val = {Symbol(1)};
    InferSymbolShapeContextTestBuilder builder("Range", "range_empty");
    auto ctx = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &start_val)
                   .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &limit_val)
                   .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &delta_val)
                   .OutputNum(1)
                   .Build();
    ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
    EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
    const auto asserts = CollectAssertStrings(shape_env);
    EXPECT_TRUE(HasSubstr(asserts, "ExpectLe(0, s0)"));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s1 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 0));
    const std::vector<Expression> start_val = {Symbol(0)};
    const std::vector<Expression> limit_val = {s1};
    const std::vector<Expression> delta_val = {Symbol(1)};
    InferSymbolShapeContextTestBuilder builder("Range", "range_nonempty");
    auto ctx = builder.AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &start_val)
                   .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &limit_val)
                   .AppendInputSymbolTensor(gert::SymbolShape({Symbol(1)}), true, &delta_val)
                   .OutputNum(1)
                   .Build();
    ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(HasSubstr(guards, "ExpectLt(0, s0)"));
  }
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_SoftmaxCrossEntropyWithLogitsUsesMaxZeroGuards) {
  auto func = GetInferFunc("SoftmaxCrossEntropyWithLogits");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 1));
  const auto s2 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));
  const auto s3 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(1, 1));
  InferSymbolShapeContextTestBuilder builder("SoftmaxCrossEntropyWithLogits", "scewl_max");
  auto ctx = builder.AppendInputSymbolTensor(gert::SymbolShape({s0, s1}))
                 .AppendInputSymbolTensor(gert::SymbolShape({s2, s3}))
                 .OutputNum(2)
                 .Build();
  ASSERT_EQ(func(ctx), GRAPH_SUCCESS);
  EXPECT_EQ(ctx->GetOutputSymbolShape(0)->GetDim(0), sym::Max(s0, s2));
  EXPECT_EQ(ctx->GetOutputSymbolShape(1)->GetDim(1), sym::Max(s1, s3));
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_StridedSliceUpperBoundAndMaskAvoidSpuriousGuards) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 0));
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_upper_le");
    BuildStridedSliceInferContext(builder, {s0}, {Symbol(0)}, {Symbol(5)}, {Symbol(1)}, 0, 0, 0, 0, 0);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(HasSubstr(guards, "ExpectLt(5, s0)"));
    EXPECT_TRUE(HasSubstr(guards, "ExpectLe(5, s0)"));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(5, MakeShared<InputShapeSource>(0, 0));
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_dim_below_end");
    BuildStridedSliceInferContext(builder, {s0}, {Symbol(0)}, {Symbol(10)}, {Symbol(1)}, 0, 0, 0, 0, 0);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), SUCCESS);
    EXPECT_EQ(ctx->GetOutputSymbolShape(0)->GetDim(0), s0);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(HasSubstr(guards, "ExpectLt(s0, 10)"));
    EXPECT_TRUE(HasSubstr(guards, "ExpectLe(s0, 10)"));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 0));
    const auto s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));
    const auto s2 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(2, 0));
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_begin_end_mask");
    BuildStridedSliceInferContext(builder, {s0}, {s1}, {s2}, {Symbol(1)}, 1, 1, 0, 0, 0);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(HasSubstr(guards, "s1"));
    EXPECT_FALSE(HasSubstr(guards, "s2"));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_neg_stride_upper_le");
    BuildStridedSliceInferContext(builder, {s0}, {Symbol(5)}, {Symbol(0)}, {Symbol(-1)}, 0, 1, 0, 0, 0);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(HasSubstr(guards, "ExpectLt(s0, 6)"));
    EXPECT_TRUE(HasSubstr(guards, "ExpectLe(s0, 6)"));
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const auto s0 = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 0));
    const auto s2 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(2, 0));
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_shrink_mask");
    BuildStridedSliceInferContext(builder, {s0}, {Symbol(0)}, {s2}, {Symbol(1)}, 0, 0, 0, 0, 1);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), SUCCESS);
    const auto guards = CollectGuardStrings(shape_env);
    EXPECT_FALSE(HasSubstr(guards, "s2"));
  }
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_StridedSliceNegConstLowerClampIncludeEquality) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  ShapeEnvAttr shape_env;
  ShapeEnvGuarder guarder(&shape_env);
  const Expression s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_neg_const_lower_le");
  BuildStridedSliceInferContext(builder, {s0}, {Symbol(-8)}, {Symbol(4)}, {Symbol(1)}, 0, 1, 0, 0, 0);
  auto ctx = builder.Build();
  ASSERT_EQ(func(ctx), SUCCESS);
  EXPECT_EQ(ctx->GetOutputSymbolShape(0)->GetDim(0), s0);
  const auto guards = CollectGuardStrings(shape_env);
  EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(s0 - Symbol(8), Symbol(0))));
  EXPECT_FALSE(HasSubstr(guards, "ExpectLt("));
  for (const auto &info : shape_env.GetAllSymbolCheckInfos()) {
    const Expression at_eq = info.expr.Replace({{s0, Symbol(8)}}).Simplify();
    bool holds = false;
    ASSERT_TRUE(at_eq.GetConstValue(holds)) << info.expr.Str().get();
    EXPECT_TRUE(holds) << info.expr.Str().get();
  }
}

TEST_F(SymbolicShapeInferFuncUT, GuardGen_StridedSliceSymbolicClampIncludeEquality) {
  auto func = GetInferFunc("StridedSlice");
  ASSERT_NE(func, nullptr);
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const Expression s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
    const Expression s1 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(1, 0));
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_sym_upper_le");
    BuildStridedSliceInferContext(builder, {s0}, {s1}, {Symbol(4)}, {Symbol(1)}, 0, 1, 0, 0, 0);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), SUCCESS);
    EXPECT_EQ(ctx->GetOutputSymbolShape(0)->GetDim(0), Symbol(0));
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(s0, s1)));
    EXPECT_FALSE(shape_env.HasSymbolCheckInfo(sym::Lt(s0, s1)));
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(Symbol(0), s1)));
    const Expression upper_at_eq = sym::Le(s0, s1).Replace({{s0, Symbol(8)}, {s1, Symbol(8)}}).Simplify();
    bool holds = false;
    ASSERT_TRUE(upper_at_eq.GetConstValue(holds));
    EXPECT_TRUE(holds);
  }
  {
    ShapeEnvAttr shape_env;
    ShapeEnvGuarder guarder(&shape_env);
    const Expression s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
    const Expression s1 = shape_env.CreateSymbol(-8, MakeShared<InputShapeSource>(1, 0));
    InferSymbolShapeContextTestBuilder builder("StridedSlice", "slice_sym_lower_le");
    BuildStridedSliceInferContext(builder, {s0}, {s1}, {Symbol(4)}, {Symbol(1)}, 0, 1, 0, 0, 0);
    auto ctx = builder.Build();
    ASSERT_EQ(func(ctx), SUCCESS);
    EXPECT_EQ(ctx->GetOutputSymbolShape(0)->GetDim(0), s0);
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(s0 + s1, Symbol(0))));
    EXPECT_FALSE(shape_env.HasSymbolCheckInfo(sym::Lt(s0 + s1, Symbol(0))));
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Lt(s1, Symbol(0))));
  }
}

}  // namespace ge
