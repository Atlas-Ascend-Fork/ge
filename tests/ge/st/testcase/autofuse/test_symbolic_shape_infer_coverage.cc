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

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "common/plugin/ge_make_unique_util.h"
#include "exe_graph/lowering/kernel_run_context_builder.h"
#include "exe_graph/runtime/infer_symbol_context.h"
#include "graph/optimize/symbolic/symbol_compute_context.h"
#include "graph/compute_graph.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"
#include "graph/optimize/symbolic/symbolic_kernel_factory.h"
#include "graph/utils/attr_utils.h"
#include "register/op_impl_registry.h"
#include "faker/space_registry_faker.h"
#include "graph_metadef/graph/debug/ge_util.h"

namespace ge {
namespace {

template <typename T>
std::vector<void *> GetVoidPtr(const std::vector<std::unique_ptr<T>> &holders) {
  std::vector<void *> result;
  result.reserve(holders.size());
  for (const auto &holder : holders) {
    result.push_back(holder.get());
  }
  return result;
}

class InferContextBuilder {
 public:
  InferContextBuilder(std::string op_type, std::string op_name)
      : op_type_(std::move(op_type)), op_name_(std::move(op_name)) {}

  ~InferContextBuilder() {
    Destroy();
  }

  InferContextBuilder &Input(const gert::SymbolShape &shape) {
    auto holder = ge::ComGraphMakeUnique<gert::SymbolTensor>();
    gert::SymbolShape input_origin_symbol_shape;
    for (size_t i = 0U; i < shape.GetDimNum(); ++i) {
      input_origin_symbol_shape.AppendDim(shape.GetDim(i));
    }
    holder->SetOriginSymbolShape(input_origin_symbol_shape);
    inputs_.emplace_back(std::move(holder));
    return *this;
  }

  InferContextBuilder &OptionalInput(const gert::SymbolShape *shape) {
    if (shape == nullptr) {
      inputs_.emplace_back(nullptr);
      return *this;
    }
    return Input(*shape);
  }

  InferContextBuilder &Outputs(size_t count) {
    outputs_.reserve(count);
    for (size_t i = 0U; i < count; ++i) {
      outputs_.emplace_back(ge::ComGraphMakeUnique<gert::SymbolShape>());
    }
    return *this;
  }

  OpDescPtr GetOrCreateOpDesc() {
    if (op_desc_ == nullptr) {
      op_desc_ = ComGraphMakeShared<OpDesc>(op_name_, op_type_);
    }
    return op_desc_;
  }

  gert::InferSymbolContext *Build() {
    auto holder = gert::KernelRunContextBuilder()
                      .Inputs(GetVoidPtr<gert::SymbolTensor>(inputs_))
                      .Outputs(GetVoidPtr<gert::SymbolShape>(outputs_))
                      .Build(op_desc_);
    context_holder_ = std::move(holder);
    return reinterpret_cast<gert::InferSymbolContext *>(context_holder_.context_);
  }

  void Destroy() {
    inputs_.clear();
    outputs_.clear();
    op_desc_.reset();
    context_holder_.value_holder_.clear();
    context_holder_.context_holder_.reset();
    context_holder_.compute_node_extend_holder_.reset();
    context_holder_.buffer_pool_ = gert::bg::BufferPool();
    context_holder_.context_ = nullptr;
  }

 private:
  std::string op_type_;
  std::string op_name_;
  OpDescPtr op_desc_;
  std::vector<std::unique_ptr<gert::SymbolTensor>> inputs_;
  std::vector<std::unique_ptr<gert::SymbolShape>> outputs_;
  gert::KernelContextHolder context_holder_;
};

gert::OpImplKernelRegistry::InferSymbolKernelFunc GetInferFunc(const char *op_type) {
  const auto &impl = gert::OpImplInferSymbolShapeRegistry::GetInstance().GetOpImpl(op_type);
  return impl;
}

class SymbolicShapeInferCoverageST : public testing::Test {
 protected:
  static void SetUpTestSuite() {
    gert::SpaceRegistryFaker::CreateDefaultSpaceRegistry();
  }
};

void SetIndexByTensorDesc(const OpDescPtr &desc, size_t index_count) {
  desc->AppendIrAttrName("indices_mask");
  desc->AppendIrInput("x", kIrInputRequired);
  desc->AppendIrInput("indices", kIrInputDynamic);
  desc->AddInputDesc(GeTensorDesc());
  desc->AddDynamicInputDesc("indices", index_count, true);
}

TEST_F(SymbolicShapeInferCoverageST, IndexByTensorPaths) {
  const auto infer = GetInferFunc("IndexByTensor");
  ASSERT_NE(infer, nullptr);
  const auto x0 = Symbol("x0");
  const auto x1 = Symbol("x1");
  const auto x2 = Symbol("x2");
  const auto x3 = Symbol("x3");

  InferContextBuilder contiguous("IndexByTensor", "index_contiguous");
  auto desc = contiguous.GetOrCreateOpDesc();
  SetIndexByTensorDesc(desc, 2U);
  AttrUtils::SetListInt(desc, "indices_mask", {0, 1, 1});
  contiguous.Input(gert::SymbolShape({x0, x1, x2, x3}))
      .Input(gert::SymbolShape({Symbol("i0"), Symbol("i1")}))
      .Input(gert::SymbolShape({Symbol("i1")}))
      .Outputs(1U);
  auto *context = contiguous.Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{x0, Symbol("i0"), Symbol("i1"), x3}));

  InferContextBuilder non_contiguous("IndexByTensor", "index_non_contiguous");
  desc = non_contiguous.GetOrCreateOpDesc();
  SetIndexByTensorDesc(desc, 2U);
  AttrUtils::SetListInt(desc, "indices_mask", {1, 0, 1});
  non_contiguous.Input(gert::SymbolShape({x0, x1, x2}))
      .Input(gert::SymbolShape({Symbol("j0")}))
      .Input(gert::SymbolShape({Symbol(1)}))
      .Outputs(1U);
  context = non_contiguous.Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)),
            (std::vector<Expression>{Symbol("j0"), x1}));

  InferContextBuilder no_index("IndexByTensor", "index_identity");
  desc = no_index.GetOrCreateOpDesc();
  SetIndexByTensorDesc(desc, 0U);
  AttrUtils::SetListInt(desc, "indices_mask", {0, 0, 0});
  no_index.Input(gert::SymbolShape({x0, x1, x2})).Outputs(1U);
  context = no_index.Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolDims(*context->GetOutputSymbolShape(0)), (std::vector<Expression>{x0, x1, x2}));

  InferContextBuilder empty_mask("IndexByTensor", "index_empty");
  desc = empty_mask.GetOrCreateOpDesc();
  SetIndexByTensorDesc(desc, 0U);
  AttrUtils::SetListInt(desc, "indices_mask", {});
  empty_mask.Input(gert::SymbolShape({x0, x1})).Outputs(1U);
  context = empty_mask.Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);

  InferContextBuilder invalid("IndexByTensor", "index_invalid");
  desc = invalid.GetOrCreateOpDesc();
  SetIndexByTensorDesc(desc, 1U);
  AttrUtils::SetListInt(desc, "indices_mask", {1, 0, 0});
  invalid.Input(gert::SymbolShape({x0, x1})).Input(gert::SymbolShape({Symbol("k0")})).Outputs(1U);
  context = invalid.Build();
  EXPECT_EQ(infer(context), UNSUPPORTED);

  InferContextBuilder mismatched_indices("IndexByTensor", "index_mismatched_indices");
  desc = mismatched_indices.GetOrCreateOpDesc();
  SetIndexByTensorDesc(desc, 2U);
  AttrUtils::SetListInt(desc, "indices_mask", {1, 0});
  mismatched_indices.Input(gert::SymbolShape({x0, x1}))
      .Input(gert::SymbolShape({Symbol("m0")}))
      .Input(gert::SymbolShape({Symbol("m1")}))
      .Outputs(1U);
  context = mismatched_indices.Build();
  EXPECT_EQ(infer(context), UNSUPPORTED);

  InferContextBuilder broadcast_failure("IndexByTensor", "index_broadcast_failure");
  desc = broadcast_failure.GetOrCreateOpDesc();
  SetIndexByTensorDesc(desc, 2U);
  AttrUtils::SetListInt(desc, "indices_mask", {1, 1});
  broadcast_failure.Input(gert::SymbolShape({x0, x1}))
      .Input(gert::SymbolShape({Symbol("b0")}))
      .Input(gert::SymbolShape({Symbol("b1")}))
      .Outputs(1U);
  context = broadcast_failure.Build();
  EXPECT_EQ(infer(context), UNSUPPORTED);
}

void SetMoeV2Attrs(const OpDescPtr &desc, int64_t drop_pad_mode, int64_t count_flag, bool before_capacity) {
  for (const auto &name :
       {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "count_flag", "before_capacity_flag"}) {
    desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(desc, "active_num", 8);
  AttrUtils::SetInt(desc, "expert_capacity", 4);
  AttrUtils::SetInt(desc, "expert_num", 2);
  AttrUtils::SetInt(desc, "drop_pad_mode", drop_pad_mode);
  AttrUtils::SetInt(desc, "count_flag", count_flag);
  AttrUtils::SetBool(desc, "before_capacity_flag", before_capacity);
}

void SetMoeV3Attrs(const OpDescPtr &desc, int64_t drop_pad_mode, int64_t token_type, bool count_flag,
                   int64_t quant_mode) {
  for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                           "count_flag", "quant_mode", "expert_range"}) {
    desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(desc, "active_num", 8);
  AttrUtils::SetInt(desc, "expert_capacity", 4);
  AttrUtils::SetInt(desc, "expert_num", 2);
  AttrUtils::SetInt(desc, "drop_pad_mode", drop_pad_mode);
  AttrUtils::SetInt(desc, "expert_token_num_type", token_type);
  AttrUtils::SetBool(desc, "count_flag", count_flag);
  AttrUtils::SetInt(desc, "quant_mode", quant_mode);
  AttrUtils::SetListInt(desc, "expert_range", {0, 2});
}

TEST_F(SymbolicShapeInferCoverageST, MoeRoutingPaths) {
  const auto n = Symbol("n");
  const auto h = Symbol("h");
  const auto k = Symbol("k");

  const auto infer_v2 = GetInferFunc("MoeInitRoutingV2");
  ASSERT_NE(infer_v2, nullptr);
  InferContextBuilder v2("MoeInitRoutingV2", "moe_v2");
  auto desc = v2.GetOrCreateOpDesc();
  SetMoeV2Attrs(desc, 0, 1, false);
  v2.Input(gert::SymbolShape({n, h})).Input(gert::SymbolShape({n, k})).Outputs(3U);
  auto *context = v2.Build();
  ASSERT_EQ(infer_v2(context), GRAPH_SUCCESS);

  InferContextBuilder v2_drop("MoeInitRoutingV2", "moe_v2_drop");
  desc = v2_drop.GetOrCreateOpDesc();
  SetMoeV2Attrs(desc, 1, 0, true);
  v2_drop.Input(gert::SymbolShape({n, h})).Input(gert::SymbolShape({n})).Outputs(4U);
  context = v2_drop.Build();
  ASSERT_EQ(infer_v2(context), GRAPH_SUCCESS);

  const auto infer_v3 = GetInferFunc("MoeInitRoutingV3");
  ASSERT_NE(infer_v3, nullptr);
  for (const int64_t quant_mode : {2, 4, 9, 11, 8, 1, 0}) {
    InferContextBuilder v3("MoeInitRoutingV3", "moe_v3");
    desc = v3.GetOrCreateOpDesc();
    SetMoeV3Attrs(desc, quant_mode == 1 ? 1 : 0, quant_mode == 11 ? 2 : 0, quant_mode == 11, quant_mode);
    v3.Input(gert::SymbolShape({n, h})).Input(gert::SymbolShape({n, k})).Outputs(4U);
    context = v3.Build();
    EXPECT_EQ(infer_v3(context), GRAPH_SUCCESS);
  }

  InferContextBuilder v3_invalid("MoeInitRoutingV3", "moe_v3_invalid");
  desc = v3_invalid.GetOrCreateOpDesc();
  SetMoeV3Attrs(desc, 0, 0, false, 99);
  v3_invalid.Input(gert::SymbolShape({n, h})).Input(gert::SymbolShape({n, k})).Outputs(4U);
  context = v3_invalid.Build();
  EXPECT_EQ(infer_v3(context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferCoverageST, MoeFinalizeRoutingBasicPaths) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  const auto rows = Symbol("rows");
  const auto h = Symbol("h");
  const auto k = Symbol("k");

  InferContextBuilder dropless("MoeFinalizeRoutingV2", "moe_finalize_dropless");
  auto desc = dropless.GetOrCreateOpDesc();
  desc->AppendIrAttrName("drop_pad_mode");
  AttrUtils::SetInt(desc, "drop_pad_mode", 0);
  dropless.Input(gert::SymbolShape({rows, h})).Input(gert::SymbolShape({rows})).Outputs(1U);
  auto *context = dropless.Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);

  InferContextBuilder drop_pad("MoeFinalizeRoutingV2", "moe_finalize_drop");
  desc = drop_pad.GetOrCreateOpDesc();
  desc->AppendIrAttrName("drop_pad_mode");
  AttrUtils::SetInt(desc, "drop_pad_mode", 1);
  drop_pad.Input(gert::SymbolShape({Symbol("experts"), Symbol("capacity"), h}))
      .Input(gert::SymbolShape({rows}))
      .Outputs(1U);
  context = drop_pad.Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);

  // Exercise optional residual/scales/index inputs used by the dropless finalize path.
  InferContextBuilder optional("MoeFinalizeRoutingV2", "moe_finalize_optional");
  desc = optional.GetOrCreateOpDesc();
  desc->AppendIrAttrName("drop_pad_mode");
  desc->AppendIrAttrName("unused1");
  desc->AppendIrAttrName("unused2");
  desc->AppendIrAttrName("unused3");
  desc->AppendIrAttrName("k");
  AttrUtils::SetInt(desc, "drop_pad_mode", 0);
  AttrUtils::SetInt(desc, "k", 1);
  const gert::SymbolShape residual_shape({rows, h});
  const gert::SymbolShape scales_shape({rows, k});
  optional.Input(gert::SymbolShape({rows, h}))
      .Input(gert::SymbolShape({rows}))
      .OptionalInput(&residual_shape)
      .OptionalInput(nullptr)
      .OptionalInput(nullptr)
      .OptionalInput(&scales_shape)
      .OptionalInput(&scales_shape)
      .Outputs(1U);
  context = optional.Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
}

class KernelComputeContextBuilder {
 public:
  KernelComputeContextBuilder(std::string op_type, std::string op_name)
      : op_type_(std::move(op_type)), op_name_(std::move(op_name)) {
    op_desc_ = ComGraphMakeShared<OpDesc>(op_name_, op_type_);
    if (op_desc_ != nullptr) {
      (void)op_desc_->AddOutputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
    }
  }

  ~KernelComputeContextBuilder() {
    inputs_.clear();
    outputs_.clear();
    tensor_outputs_.clear();
    op_desc_.reset();
    context_holder_.value_holder_.clear();
    context_holder_.context_holder_.reset();
    context_holder_.compute_node_extend_holder_.reset();
    context_holder_.buffer_pool_ = gert::bg::BufferPool();
    context_holder_.context_ = nullptr;
  }

  KernelComputeContextBuilder &Input(const std::vector<int64_t> &desc_shape, const std::vector<Expression> &values) {
    auto holder = ge::ComGraphMakeUnique<gert::SymbolTensor>();
    if (holder == nullptr) {
      return *this;
    }
    gert::SymbolShape origin_shape;
    for (const auto dim : desc_shape) {
      origin_shape.AppendDim(Symbol(dim));
    }
    holder->SetOriginSymbolShape(origin_shape);
    SymbolicInferUtil::SetSymbolicValues(*holder, values);
    inputs_.emplace_back(std::move(holder));
    (void)op_desc_->AddInputDesc(GeTensorDesc(GeShape(desc_shape), FORMAT_ND, DT_INT64));
    return *this;
  }

  OpDescPtr GetOrCreateOpDesc() {
    return op_desc_;
  }

  KernelComputeContextBuilder &Outputs(size_t count) {
    outputs_.reserve(count);
    for (size_t i = 0U; i < count; ++i) {
      outputs_.emplace_back(ge::ComGraphMakeUnique<gert::SymbolShape>());
    }
    return *this;
  }

  KernelComputeContextBuilder &TensorOutputs(size_t count) {
    tensor_outputs_.reserve(count);
    for (size_t i = 0U; i < count; ++i) {
      tensor_outputs_.emplace_back(ge::ComGraphMakeUnique<gert::SymbolTensor>());
    }
    return *this;
  }

  gert::InferSymbolComputeContext *Build() {
    if (op_desc_ == nullptr) {
      return nullptr;
    }
    auto output_ptrs = tensor_outputs_.empty() ? GetVoidPtr<gert::SymbolShape>(outputs_)
                                               : GetVoidPtr<gert::SymbolTensor>(tensor_outputs_);
    context_holder_ = gert::KernelRunContextBuilder()
                          .Inputs(GetVoidPtr<gert::SymbolTensor>(inputs_))
                          .Outputs(std::move(output_ptrs))
                          .Build(op_desc_);
    return reinterpret_cast<gert::InferSymbolComputeContext *>(context_holder_.context_);
  }

 private:
  std::string op_type_;
  std::string op_name_;
  OpDescPtr op_desc_;
  std::vector<std::unique_ptr<gert::SymbolTensor>> inputs_;
  std::vector<std::unique_ptr<gert::SymbolShape>> outputs_;
  std::vector<std::unique_ptr<gert::SymbolTensor>> tensor_outputs_;
  gert::KernelContextHolder context_holder_;
};

TEST_F(SymbolicShapeInferCoverageST, BinaryCompareSymbolicKernelCoverage) {
  const std::vector<std::string> compare_ops = {"Less", "LessEqual", "Equal", "NotEqual", "Greater", "GreaterEqual"};
  for (const auto &op_type : compare_ops) {
    const auto kernel = SymbolicKernelFactory::GetInstance().Create(op_type);
    ASSERT_NE(kernel, nullptr);
    KernelComputeContextBuilder builder(op_type, op_type + "_numeric_inputs");
    builder.Input({2}, {Symbol(1), Symbol(2)}).Input({2}, {Symbol(2), Symbol(3)}).TensorOutputs(1U);
    auto *context = builder.Build();
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(kernel(context), GRAPH_SUCCESS) << "op_type=" << op_type;
  }

  const auto less_kernel = SymbolicKernelFactory::GetInstance().Create("Less");
  ASSERT_NE(less_kernel, nullptr);
  const auto bool_value0 = sym::Lt(Symbol("lhs0"), Symbol("lhs1"));
  const auto bool_value1 = sym::Ge(Symbol("lhs2"), Symbol("lhs3"));
  KernelComputeContextBuilder mismatched_dtype("Less", "less_cast_bool_symbolic_value");
  mismatched_dtype.Input({2}, {bool_value0, bool_value1}).Input({2}, {Symbol(0), Symbol(1)}).TensorOutputs(1U);
  const auto mismatched_desc = mismatched_dtype.GetOrCreateOpDesc();
  ASSERT_NE(mismatched_desc, nullptr);
  mismatched_desc->MutableInputDesc(0)->SetDataType(DT_INT32);
  mismatched_desc->MutableInputDesc(1)->SetDataType(DT_INT32);
  auto *mismatched_context = mismatched_dtype.Build();
  ASSERT_NE(mismatched_context, nullptr);
  EXPECT_EQ(less_kernel(mismatched_context), UNSUPPORTED);

  const auto equal_kernel = SymbolicKernelFactory::GetInstance().Create("Equal");
  ASSERT_NE(equal_kernel, nullptr);
  KernelComputeContextBuilder bool_inputs("Equal", "equal_bool_symbolic_values");
  bool_inputs.Input({2}, {bool_value0, bool_value1}).Input({2}, {bool_value0, bool_value1}).TensorOutputs(1U);
  const auto bool_desc = bool_inputs.GetOrCreateOpDesc();
  ASSERT_NE(bool_desc, nullptr);
  bool_desc->MutableInputDesc(0)->SetDataType(DT_BOOL);
  bool_desc->MutableInputDesc(1)->SetDataType(DT_BOOL);
  auto *bool_context = bool_inputs.Build();
  ASSERT_NE(bool_context, nullptr);
  EXPECT_EQ(equal_kernel(bool_context), GRAPH_SUCCESS);
}

// Conv2D 用例公共配置：IR 输入/输出 + 属性 + 输入 desc 的 origin format
struct Conv2DAttrValues {
  std::vector<int64_t> strides{1, 1, 1, 1};
  std::vector<int64_t> pads{0, 0, 0, 0};
  std::vector<int64_t> dilations{1, 1, 1, 1};
  int64_t groups = 1;
};

void SetupConv2DContext(InferContextBuilder &builder, const Conv2DAttrValues &attrs, const Format x_format,
                        const Format w_format) {
  auto desc = builder.GetOrCreateOpDesc();
  for (const auto &name :
       {"strides", "pads", "dilations", "groups", "data_format", "offset_x", "padding", "enable_hf32"}) {
    desc->AppendIrAttrName(name);
  }
  desc->AppendIrInput("x", kIrInputRequired);
  desc->AppendIrInput("filter", kIrInputRequired);
  desc->AppendIrOutput("y", kIrOutputRequired);
  desc->AppendIrOutput("y1", kIrOutputRequired);
  (void)desc->AddInputDesc("x", GeTensorDesc(GeShape(), x_format, DT_FLOAT));
  (void)desc->AddInputDesc("filter", GeTensorDesc(GeShape(), w_format, DT_FLOAT));
  (void)desc->AddOutputDesc(GeTensorDesc(GeShape(), x_format, DT_FLOAT));
  (void)desc->AddOutputDesc(GeTensorDesc(GeShape(), x_format, DT_FLOAT));
  const auto x_desc = desc->MutableInputDesc(0U);
  if (x_desc != nullptr) {
    x_desc->SetFormat(x_format);
    x_desc->SetOriginFormat(x_format);
  }
  const auto w_desc = desc->MutableInputDesc(1U);
  if (w_desc != nullptr) {
    w_desc->SetFormat(w_format);
    w_desc->SetOriginFormat(w_format);
  }
  AttrUtils::SetListInt(desc, "strides", attrs.strides);
  AttrUtils::SetListInt(desc, "pads", attrs.pads);
  AttrUtils::SetListInt(desc, "dilations", attrs.dilations);
  AttrUtils::SetInt(desc, "groups", attrs.groups);
  AttrUtils::SetStr(desc, "data_format", "NCHW");
  AttrUtils::SetInt(desc, "offset_x", 0);
  AttrUtils::SetStr(desc, "padding", "EXPLICIT");
  AttrUtils::SetBool(desc, "enable_hf32", false);
}

TEST_F(SymbolicShapeInferCoverageST, Conv2DSamePaddingIndependentSpatialAxes) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  for (const auto &dims : std::vector<std::pair<int64_t, int64_t>>{{6, 4}, {4, 6}, {6, 6}, {4, 4}}) {
    SCOPED_TRACE(::testing::Message() << "height=" << dims.first << ", width=" << dims.second);
    Conv2DAttrValues attrs;
    attrs.strides = {1, 1, 3, 3};
    InferContextBuilder builder("Conv2D", "conv2d_same_axes");
    SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
    AttrUtils::SetStr(builder.GetOrCreateOpDesc(), "padding", "SAME");
    builder.Input(gert::SymbolShape({Symbol(1), Symbol(1), Symbol(dims.first), Symbol(dims.second)}))
        .Input(gert::SymbolShape({Symbol(1), Symbol(1), Symbol(3), Symbol(3)}))
        .Outputs(2U);
    auto *context = builder.Build();
    ASSERT_EQ(infer(context), GRAPH_SUCCESS);
    EXPECT_EQ(*context->GetOutputSymbolShape(0),
              gert::SymbolShape({Symbol(1), Symbol(1), Symbol((dims.first + 2) / 3), Symbol((dims.second + 2) / 3)}));
  }
}

TEST_F(SymbolicShapeInferCoverageST, RotaryMulSymbolShape) {
  const auto infer = GetInferFunc("RotaryMul");
  ASSERT_NE(infer, nullptr);
  const gert::SymbolShape x({Symbol(2), Symbol(16), Symbol(64)});
  InferContextBuilder builder("RotaryMul", "rotary_mul");
  ASSERT_NE(builder.GetOrCreateOpDesc(), nullptr);
  auto context = builder.Input(x).Outputs(1U).Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(*context->GetOutputSymbolShape(0), x);
}

TEST_F(SymbolicShapeInferCoverageST, InplaceAddRmsNormSymbolShape) {
  const auto infer = GetInferFunc("InplaceAddRmsNorm");
  ASSERT_NE(infer, nullptr);
  const gert::SymbolShape x({Symbol(2), Symbol(3), Symbol(4)});
  const gert::SymbolShape gamma({Symbol(4)});
  InferContextBuilder builder("InplaceAddRmsNorm", "inplace_add_rms_norm");
  ASSERT_NE(builder.GetOrCreateOpDesc(), nullptr);
  auto context = builder.Input(x).Input(x).Input(gamma).Outputs(3U).Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(*context->GetOutputSymbolShape(0), x);
  EXPECT_EQ(*context->GetOutputSymbolShape(1), gert::SymbolShape({Symbol(2), Symbol(3), Symbol(1)}));
  EXPECT_EQ(*context->GetOutputSymbolShape(2), x);
}

TEST_F(SymbolicShapeInferCoverageST, ChunkGatedDeltaRuleSymbolShape) {
  const auto infer = GetInferFunc("ChunkGatedDeltaRule");
  ASSERT_NE(infer, nullptr);
  const gert::SymbolShape value({Symbol(2), Symbol(8), Symbol(16)});
  const gert::SymbolShape beta({Symbol(2), Symbol(8)});
  const gert::SymbolShape state({Symbol(2), Symbol(4), Symbol(8), Symbol(16)});
  InferContextBuilder builder("ChunkGatedDeltaRule", "chunk_gated_delta_rule");
  ASSERT_NE(builder.GetOrCreateOpDesc(), nullptr);
  auto context = builder.Input(value).Input(value).Input(value).Input(beta).Input(state).Outputs(2U).Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(*context->GetOutputSymbolShape(0), value);
  EXPECT_EQ(*context->GetOutputSymbolShape(1), state);
}

}  // namespace
}  // namespace ge
