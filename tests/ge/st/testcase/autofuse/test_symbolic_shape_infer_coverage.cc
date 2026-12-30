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
#include "faker/space_registry_faker.h"
#include "graph/compute_graph.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_symbolizer.h"
#include "graph/optimize/symbolic/shape_env_guarder.h"
#include "graph/optimize/symbolic/symbol_compute_context.h"
#include "graph/optimize/symbolic/symbolic_kernel_factory.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/graph_utils.h"
#include "graph_metadef/graph/debug/ge_util.h"
#include "register/op_impl_registry.h"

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

  // 按 IR 名称添加输入：KernelRunContextBuilder 依赖输入名与 IR 原型做实例映射，
  // optional input 只有按名加 desc 才能被 GetOptionalInputSymbolShape 取到
  InferContextBuilder &NamedInput(const std::string &name, const gert::SymbolShape &shape) {
    (void)AddInputDescWithFormat(name, FORMAT_ND);
    return Input(shape);
  }

  InferContextBuilder &InputWithValues(const gert::SymbolShape &shape, const std::vector<Expression> &values) {
    auto holder = ge::ComGraphMakeUnique<gert::SymbolTensor>();
    gert::SymbolShape input_origin_symbol_shape;
    for (size_t i = 0U; i < shape.GetDimNum(); ++i) {
      input_origin_symbol_shape.AppendDim(shape.GetDim(i));
    }
    holder->SetOriginSymbolShape(input_origin_symbol_shape);
    SymbolicInferUtil::SetSymbolicValues(*holder, values);
    inputs_.emplace_back(std::move(holder));
    return *this;
  }

  // 登记输入 desc（需要指定 origin format 的算子用，如 Conv2D / BNTrainingReduce）
  InferContextBuilder &AddInputDescWithFormat(const std::string &name, const Format format) {
    if (op_desc_ == nullptr) {
      op_desc_ = ComGraphMakeShared<OpDesc>(op_name_, op_type_);
    }
    (void)op_desc_->AddInputDesc(name, GeTensorDesc(GeShape(), format, DT_FLOAT));
    const auto desc = op_desc_->MutableInputDesc(op_desc_->GetAllInputsSize() - 1U);
    if (desc != nullptr) {
      desc->SetFormat(format);
      desc->SetOriginFormat(format);
    }
    return *this;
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
    if (op_desc_ == nullptr) {
      op_desc_ = ComGraphMakeShared<OpDesc>(op_name_, op_type_);
    }
    // 未按名登记 desc 的用例（如只关心 attrs/shape 的算子）补齐匿名 desc，
    // 保证 anchor 数与传入的输入个数一致（否则 CreateComputeNodeInfo 断言失败）
    if (op_desc_ != nullptr) {
      while (op_desc_->GetAllInputsSize() < inputs_.size()) {
        (void)op_desc_->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_FLOAT));
      }
    }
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

TEST_F(SymbolicShapeInferCoverageST, GetCondInputNullAndCastUpstreamPaths) {
  auto graph = ComGraphMakeShared<ComputeGraph>("cond_input_cov_graph");
  ASSERT_NE(graph, nullptr);
  const auto add_single_io_node = [&graph](const char *name, const char *type) -> NodePtr {
    auto op_desc = ComGraphMakeShared<OpDesc>(name, type);
    if (op_desc == nullptr) {
      return nullptr;
    }
    (void)op_desc->AddInputDesc(GeTensorDesc());
    (void)op_desc->AddOutputDesc(GeTensorDesc());
    return graph->AddNode(op_desc);
  };

  auto if_node = add_single_io_node("if_node", "If");
  ASSERT_NE(if_node, nullptr);
  EXPECT_EQ(SymbolicInferUtil::GetCondInput(if_node), nullptr);

  auto cast_node = add_single_io_node("cast_node", "Cast");
  ASSERT_NE(cast_node, nullptr);
  ASSERT_EQ(GraphUtils::AddEdge(cast_node->GetOutDataAnchor(0), if_node->GetInDataAnchor(0)), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetCondInput(if_node), nullptr);

  auto data_node = add_single_io_node("cond_data", "Data");
  ASSERT_NE(data_node, nullptr);
  ASSERT_EQ(GraphUtils::AddEdge(data_node->GetOutDataAnchor(0), cast_node->GetInDataAnchor(0)), GRAPH_SUCCESS);
  EXPECT_EQ(SymbolicInferUtil::GetCondInput(if_node), data_node);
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

  // desc_shape 用于 GetConstInputDims 读取静态输入 shape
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
    if (!tensor_outputs_.empty()) {
      context_holder_ = gert::KernelRunContextBuilder()
                            .Inputs(GetVoidPtr<gert::SymbolTensor>(inputs_))
                            .Outputs(GetVoidPtr<gert::SymbolTensor>(tensor_outputs_))
                            .Build(op_desc_);
    } else {
      context_holder_ = gert::KernelRunContextBuilder()
                            .Inputs(GetVoidPtr<gert::SymbolTensor>(inputs_))
                            .Outputs(GetVoidPtr<gert::SymbolShape>(outputs_))
                            .Build(op_desc_);
    }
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

void SetMoeV2AttrsLogCov(const OpDescPtr &desc, int64_t drop_pad_mode) {
  for (const auto &name :
       {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "count_flag", "before_capacity_flag"}) {
    desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(desc, "active_num", 8);
  AttrUtils::SetInt(desc, "expert_capacity", 4);
  AttrUtils::SetInt(desc, "expert_num", 2);
  AttrUtils::SetInt(desc, "drop_pad_mode", drop_pad_mode);
  AttrUtils::SetInt(desc, "count_flag", 1);
  AttrUtils::SetBool(desc, "before_capacity_flag", false);
}

void SetMoeV3AttrsLogCov(const OpDescPtr &desc, int64_t drop_pad_mode, int64_t token_type, int64_t quant_mode) {
  for (const auto &name : {"active_num", "expert_capacity", "expert_num", "drop_pad_mode", "expert_token_num_type",
                           "count_flag", "quant_mode", "expert_range"}) {
    desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(desc, "active_num", 8);
  AttrUtils::SetInt(desc, "expert_capacity", 4);
  AttrUtils::SetInt(desc, "expert_num", 2);
  AttrUtils::SetInt(desc, "drop_pad_mode", drop_pad_mode);
  AttrUtils::SetInt(desc, "expert_token_num_type", token_type);
  AttrUtils::SetBool(desc, "count_flag", false);
  AttrUtils::SetInt(desc, "quant_mode", quant_mode);
  AttrUtils::SetListInt(desc, "expert_range", {0, 2});
}

void SetMoeFinalizeAttrs(const OpDescPtr &desc, int64_t drop_pad_mode, int64_t k_attr) {
  for (const auto &name : {"drop_pad_mode", "expert_capacity", "expert_num", "active_num", "k"}) {
    desc->AppendIrAttrName(name);
  }
  AttrUtils::SetInt(desc, "drop_pad_mode", drop_pad_mode);
  AttrUtils::SetInt(desc, "expert_capacity", 4);
  AttrUtils::SetInt(desc, "expert_num", 2);
  AttrUtils::SetInt(desc, "active_num", 8);
  AttrUtils::SetInt(desc, "k", k_attr);
  // 显式声明输入，保证 optional input 的索引与 infer 实现一致
  desc->AppendIrInput("expanded_x", kIrInputRequired);
  desc->AppendIrInput("row_idx", kIrInputRequired);
  desc->AppendIrInput("skip1", kIrInputOptional);
  desc->AppendIrInput("skip2", kIrInputOptional);
  desc->AppendIrInput("bias", kIrInputOptional);
  desc->AppendIrInput("scales", kIrInputOptional);
  desc->AppendIrInput("expert_idx", kIrInputOptional);
  desc->AppendIrOutput("y", kIrOutputRequired);
  // optional input 的索引来自 IR 原型，需要节点上有对应的输入 anchor，故补齐 7 个 input desc
  for (size_t i = 0U; i < 7U; ++i) {
    (void)desc->AddInputDesc(GeTensorDesc());
  }
}

void SetupFinalizeDesc(const OpDescPtr &desc, int64_t drop_pad_mode, int64_t k_attr) {
  for (const auto &attr : {"drop_pad_mode", "expert_capacity", "expert_num", "active_num", "k"}) {
    desc->AppendIrAttrName(attr);
  }
  AttrUtils::SetInt(desc, "drop_pad_mode", drop_pad_mode);
  AttrUtils::SetInt(desc, "expert_capacity", 4);
  AttrUtils::SetInt(desc, "expert_num", 2);
  AttrUtils::SetInt(desc, "active_num", 8);
  AttrUtils::SetInt(desc, "k", k_attr);
  desc->AppendIrInput("expanded_x", kIrInputRequired);
  desc->AppendIrInput("row_idx", kIrInputRequired);
  desc->AppendIrInput("skip1", kIrInputOptional);
  desc->AppendIrInput("skip2", kIrInputOptional);
  desc->AppendIrInput("bias", kIrInputOptional);
  desc->AppendIrInput("scales", kIrInputOptional);
  desc->AppendIrInput("expert_idx", kIrInputOptional);
  desc->AppendIrOutput("y", kIrOutputRequired);
  (void)desc->AddOutputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT64));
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

// x 的 origin format 既非 NCHW 也非 NHWC（conv2d.cc:113）

// x 的 origin format 既非 NCHW 也非 NHWC，符号推导返回参数非法
TEST_F(SymbolicShapeInferCoverageST, Conv2DInvalidXFormat) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  InferContextBuilder builder("Conv2D", "conv2dinvalidxformat");
  SetupConv2DContext(builder, attrs, FORMAT_ND, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// filter 的 origin format 不在 NCHW/NHWC/HWCN 之内
TEST_F(SymbolicShapeInferCoverageST, Conv2DInvalidWFormat) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  InferContextBuilder builder("Conv2D", "conv2dinvalidwformat");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_ND);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// groups 小于等于 0 属非法属性
TEST_F(SymbolicShapeInferCoverageST, Conv2DInvalidGroups) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.groups = 0;
  InferContextBuilder builder("Conv2D", "conv2dinvalidgroups");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// groups 为 1 时 in_channels 不能被 kernel_channels 整除
TEST_F(SymbolicShapeInferCoverageST, Conv2DInChannelsNotDivisible) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.groups = 1;
  InferContextBuilder builder("Conv2D", "conv2dinchannelsnotdivisible");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(3), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// Conv2DV2 的同一整除校验分支
TEST_F(SymbolicShapeInferCoverageST, Conv2DV2InChannelsNotDivisible) {
  const auto infer = GetInferFunc("Conv2DV2");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.groups = 1;
  InferContextBuilder builder("Conv2DV2", "conv2dv2inchannelsnotdivisible");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(3), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// out_channels 不能被有效 groups 整除
TEST_F(SymbolicShapeInferCoverageST, Conv2DOutChannelsNotDivisibleByGroups) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.groups = 2;
  InferContextBuilder builder("Conv2D", "conv2doutchannelsnotdivisiblebygroups");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(3), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// strides 列表维数不是 4
TEST_F(SymbolicShapeInferCoverageST, Conv2DInvalidStridesSize) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.strides = {1, 1, 1};
  InferContextBuilder builder("Conv2D", "conv2dinvalidstridessize");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// strides 中存在非正值
TEST_F(SymbolicShapeInferCoverageST, Conv2DNonPositiveStrides) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.strides = {1, 1, 0, 1};
  InferContextBuilder builder("Conv2D", "conv2dnonpositivestrides");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// dilations 列表维数不是 4
TEST_F(SymbolicShapeInferCoverageST, Conv2DInvalidDilationsSize) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.dilations = {1, 1};
  InferContextBuilder builder("Conv2D", "conv2dinvaliddilationssize");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// dilations 中存在非正值
TEST_F(SymbolicShapeInferCoverageST, Conv2DNonPositiveDilations) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.dilations = {1, 1, 0, 1};
  InferContextBuilder builder("Conv2D", "conv2dnonpositivedilations");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({{Symbol("n"), Symbol(4), Symbol("h"), Symbol("w")}}))
      .Input(gert::SymbolShape({{Symbol(8), Symbol(2), Symbol(3), Symbol(3)}}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// x 的 rank 非 2
TEST_F(SymbolicShapeInferCoverageST, MoeInitRoutingV2InvalidXRank) {
  const auto infer = GetInferFunc("MoeInitRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeInitRoutingV2", "moe_v2_x_rank");
  SetMoeV2AttrsLogCov(builder.GetOrCreateOpDesc(), 0);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("h"), Symbol("extra")}))
      .Input(gert::SymbolShape({Symbol("n"), Symbol("k")}))
      .Outputs(4U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// expert_idx 的 rank 既非 1 也非 2
TEST_F(SymbolicShapeInferCoverageST, MoeInitRoutingV2InvalidExpertIdxRank) {
  const auto infer = GetInferFunc("MoeInitRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeInitRoutingV2", "moe_v2_idx_rank");
  SetMoeV2AttrsLogCov(builder.GetOrCreateOpDesc(), 0);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("a"), Symbol("b"), Symbol("c")}))
      .Outputs(4U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// x 的 dim0 与 expert_idx 的 dim0 不相等
TEST_F(SymbolicShapeInferCoverageST, MoeInitRoutingV2TokenDimMismatch) {
  const auto infer = GetInferFunc("MoeInitRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeInitRoutingV2", "moe_v2_token_mismatch");
  SetMoeV2AttrsLogCov(builder.GetOrCreateOpDesc(), 0);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("m"), Symbol("k")}))
      .Outputs(4U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// drop_pad_mode 不是 0/1
TEST_F(SymbolicShapeInferCoverageST, MoeInitRoutingV2InvalidDropPadMode) {
  const auto infer = GetInferFunc("MoeInitRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeInitRoutingV2", "moe_v2_drop_pad");
  SetMoeV2AttrsLogCov(builder.GetOrCreateOpDesc(), 5);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("n"), Symbol("k")}))
      .Outputs(4U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// MoeInitRoutingV3 的 drop_pad_mode 非法
TEST_F(SymbolicShapeInferCoverageST, MoeInitRoutingV3InvalidDropPadMode) {
  const auto infer = GetInferFunc("MoeInitRoutingV3");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeInitRoutingV3", "moe_v3_drop_pad");
  SetMoeV3AttrsLogCov(builder.GetOrCreateOpDesc(), 5, 0, 0);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("n"), Symbol("k")}))
      .Outputs(4U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// MoeInitRoutingV3 的 expert_token_num_type 非法
TEST_F(SymbolicShapeInferCoverageST, MoeInitRoutingV3InvalidTokenType) {
  const auto infer = GetInferFunc("MoeInitRoutingV3");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeInitRoutingV3", "moe_v3_token_type");
  SetMoeV3AttrsLogCov(builder.GetOrCreateOpDesc(), 0, 5, 0);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("n"), Symbol("k")}))
      .Outputs(4U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// MoeInitRoutingV3 的 quant_mode 不是已知量化模式
TEST_F(SymbolicShapeInferCoverageST, MoeInitRoutingV3InvalidQuantMode) {
  const auto infer = GetInferFunc("MoeInitRoutingV3");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeInitRoutingV3", "moe_v3_quant");
  SetMoeV3AttrsLogCov(builder.GetOrCreateOpDesc(), 0, 0, 99);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("n"), Symbol("k")}))
      .Outputs(4U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// expanded_x/row_idx 的 rank 非法
TEST_F(SymbolicShapeInferCoverageST, MoeFinalizeInvalidInputRank) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "moe_finalize_rank");
  SetMoeFinalizeAttrs(builder.GetOrCreateOpDesc(), 0, 1);
  builder.Input(gert::SymbolShape({Symbol("a"), Symbol("b"), Symbol("c"), Symbol("d")}))
      .Input(gert::SymbolShape({Symbol("rows")}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// drop_pad_mode 超出 [0, 3]
TEST_F(SymbolicShapeInferCoverageST, MoeFinalizeInvalidDropPadMode) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "moe_finalize_drop_pad");
  SetMoeFinalizeAttrs(builder.GetOrCreateOpDesc(), 5, 1);
  builder.Input(gert::SymbolShape({Symbol("rows"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("rows")}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// expanded_x 的 rank 与 drop_pad_mode 冲突
TEST_F(SymbolicShapeInferCoverageST, MoeFinalizeRankConflict) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "moe_finalize_rank_conflict");
  SetMoeFinalizeAttrs(builder.GetOrCreateOpDesc(), 0, 1);
  builder.Input(gert::SymbolShape({Symbol("e"), Symbol("c"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("rows")}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// top-k 属性小于等于 0
TEST_F(SymbolicShapeInferCoverageST, MoeFinalizeInvalidTopK) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "moe_finalize_topk");
  SetMoeFinalizeAttrs(builder.GetOrCreateOpDesc(), 0, 0);
  builder.Input(gert::SymbolShape({Symbol("rows"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("rows")}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// dropless 场景 expanded_x 的 dim0 与 row_idx 的 dim0 不一致
TEST_F(SymbolicShapeInferCoverageST, MoeFinalizeExpandedRowsMismatch) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "moe_finalize_expanded_rows");
  SetMoeFinalizeAttrs(builder.GetOrCreateOpDesc(), 0, 1);
  builder.Input(gert::SymbolShape({Symbol("rows"), Symbol("h")}))
      .Input(gert::SymbolShape({Symbol("other_rows")}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// scales 的 rank 不是 2
TEST_F(SymbolicShapeInferCoverageST, FinalizeScalesRankInvalid) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_scales_rank");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 1);
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("scales", gert::SymbolShape({Symbol(4), Symbol(1), Symbol(9)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// scales 末维与 top-k 属性不一致
TEST_F(SymbolicShapeInferCoverageST, FinalizeScalesTopKMismatch) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_scales_topk");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 3);
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("scales", gert::SymbolShape({Symbol(4), Symbol(5)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// scales 的 dim0 与 row_idx 的 dim0/k 不一致
TEST_F(SymbolicShapeInferCoverageST, FinalizeScalesRowMismatch) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_scales_row");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 2);
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("scales", gert::SymbolShape({Symbol(5), Symbol(2)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// 可选输入 skip1 的 rank 不是 2
TEST_F(SymbolicShapeInferCoverageST, FinalizeOptionalRankInvalid) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_opt_rank");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 1);
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("skip1", gert::SymbolShape({Symbol(4), Symbol(8), Symbol(2)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// 可选输入的隐藏维与 expanded_x 末维不一致
TEST_F(SymbolicShapeInferCoverageST, FinalizeOptionalHiddenDimMismatch) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_opt_hidden");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 1);
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("skip1", gert::SymbolShape({Symbol(4), Symbol(9)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// expert_idx 的 rank 不是 2
TEST_F(SymbolicShapeInferCoverageST, FinalizeExpertIdxRankInvalid) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_expert_rank");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 1);
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("expert_idx", gert::SymbolShape({Symbol(4)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// expert_idx 的末维与 k 不一致
TEST_F(SymbolicShapeInferCoverageST, FinalizeExpertIdxTopKMismatch) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_expert_topk");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 2);
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("expert_idx", gert::SymbolShape({Symbol(4), Symbol(3)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// 多个可选输入之间的行数不一致
TEST_F(SymbolicShapeInferCoverageST, FinalizeOptionalRowMismatch) {
  const auto infer = GetInferFunc("MoeFinalizeRoutingV2");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("MoeFinalizeRoutingV2", "fin_opt_row");
  SetupFinalizeDesc(builder.GetOrCreateOpDesc(), 0, 2);
  // scales 通过行数/ top-k 校验（rows = 4/2 = 2），skip1 行数 3 与之不一致
  builder.NamedInput("expanded_x", gert::SymbolShape({Symbol(4), Symbol(8)}))
      .NamedInput("row_idx", gert::SymbolShape({Symbol(4)}))
      .NamedInput("skip1", gert::SymbolShape({Symbol(3), Symbol(8)}))
      .NamedInput("scales", gert::SymbolShape({Symbol(2), Symbol(2)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// Pad 的 paddings 张量没有符号值
TEST_F(SymbolicShapeInferCoverageST, PadWithoutPaddingValue) {
  const auto infer = GetInferFunc("Pad");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("Pad", "pad_no_value");
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("c"), Symbol("h"), Symbol("w")}))
      .Input(gert::SymbolShape({Symbol(4), Symbol(2)}))
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// BiasAddGrad 的 data_format 既非 NHWC 也非 NCHW
TEST_F(SymbolicShapeInferCoverageST, BiasAddGradInvalidDataFormat) {
  const auto infer = GetInferFunc("BiasAddGrad");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("BiasAddGrad", "bias_add_grad_format");
  auto desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("data_format");
  AttrUtils::SetStr(desc, "data_format", "ABCD");
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("c"), Symbol("h"), Symbol("w")})).Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// LayerNorm 的 begin_norm_axis 越界
TEST_F(SymbolicShapeInferCoverageST, LayerNormInvalidAxis) {
  const auto infer = GetInferFunc("LayerNorm");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("LayerNorm", "layernorm_axis");
  auto desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("begin_norm_axis");
  AttrUtils::SetInt(desc, "begin_norm_axis", 100);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("c"), Symbol("h"), Symbol("w")})).Outputs(3U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// Conv2DBackpropInputD 的 input_size 属性维数不是 4
TEST_F(SymbolicShapeInferCoverageST, Conv2DBackpropInvalidDimNum) {
  const auto infer = GetInferFunc("Conv2DBackpropInputD");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("Conv2DBackpropInputD", "conv2d_backprop_dim");
  auto desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("input_size");
  AttrUtils::SetListInt(desc, "input_size", {1, 2, 3});
  builder.Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// Pack 的 axis 越界
TEST_F(SymbolicShapeInferCoverageST, PackInvalidAxis) {
  const auto infer = GetInferFunc("Pack");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("Pack", "pack_axis");
  auto desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("axis");
  desc->AppendIrAttrName("N");
  AttrUtils::SetInt(desc, "axis", 100);
  AttrUtils::SetInt(desc, "N", 1);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("c")})).Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// Unpack 的输出个数与 num 属性不匹配
TEST_F(SymbolicShapeInferCoverageST, UnpackNumMismatch) {
  const auto infer = GetInferFunc("Unpack");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("Unpack", "unpack_num");
  auto desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("num");
  desc->AppendIrAttrName("axis");
  AttrUtils::SetInt(desc, "num", 2);
  AttrUtils::SetInt(desc, "axis", 0);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("c")})).Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), GRAPH_FAILED);
}

// Unpack 的 axis 越界
TEST_F(SymbolicShapeInferCoverageST, UnpackInvalidAxis) {
  const auto infer = GetInferFunc("Unpack");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("Unpack", "unpack_axis");
  auto desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("num");
  desc->AppendIrAttrName("axis");
  AttrUtils::SetInt(desc, "num", 2);
  AttrUtils::SetInt(desc, "axis", 100);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("c")})).Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

// Slice 的切片区间超出输入维度
TEST_F(SymbolicShapeInferCoverageST, SliceRangeExceedsInput) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("Slice");
  ASSERT_NE(kernel, nullptr);
  KernelComputeContextBuilder builder("Slice", "slice_range");
  builder.Input({2, 3}, {Symbol(0), Symbol(1), Symbol(2), Symbol(3), Symbol(4), Symbol(5)})
      .Input({2}, {Symbol(0), Symbol(1)})
      .Input({2}, {Symbol(5), Symbol(2)})
      .Outputs(1U);
  EXPECT_EQ(kernel(builder.Build()), UNSUPPORTED);
}

// TensorScatterUpdate 的 updates 维度与 indices/x 的推导结果不一致
TEST_F(SymbolicShapeInferCoverageST, TensorScatterUpdateDimsMismatch) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("TensorScatterUpdate");
  ASSERT_NE(kernel, nullptr);
  KernelComputeContextBuilder builder("TensorScatterUpdate", "scatter_dims");
  // x=[2,2,3]、indices=[2,2]（index_depth=2）、updates 应为 [2,3]，这里给 [2,5]
  builder
      .Input({2, 2, 3}, {Symbol(0), Symbol(1), Symbol(2), Symbol(3), Symbol(4), Symbol(5), Symbol(6), Symbol(7),
                         Symbol(8), Symbol(9), Symbol(10), Symbol(11)})
      .Input({2, 2}, {Symbol(0), Symbol(0), Symbol(1), Symbol(1)})
      .Input({2, 5}, {Symbol(0), Symbol(1), Symbol(2), Symbol(3), Symbol(4), Symbol(5), Symbol(6), Symbol(7), Symbol(8),
                      Symbol(9)})
      .Outputs(1U);
  EXPECT_EQ(kernel(builder.Build()), UNSUPPORTED);
}

// 同一算子重复注册 host 符号计算 kernel
TEST_F(SymbolicShapeInferCoverageST, RegisterCreatorDuplicate) {
  auto &factory = SymbolicKernelFactory::GetInstance();
  InferSymbolComputeKernelFunc creator = [](gert::InferSymbolComputeContext *context) -> UINT32 {
    (void)context;
    return GRAPH_SUCCESS;
  };
  const std::string op_type = "LogCovDupRegisterOp";
  EXPECT_EQ(factory.RegisterCreator(op_type, creator), GRAPH_SUCCESS);
  EXPECT_EQ(factory.RegisterCreator(op_type, creator), GRAPH_FAILED);
}

// TensorScatterUpdate 的 indices 坐标越界
TEST_F(SymbolicShapeInferCoverageST, TensorScatterUpdateCoordinateOutOfRange) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("TensorScatterUpdate");
  ASSERT_NE(kernel, nullptr);
  KernelComputeContextBuilder builder("TensorScatterUpdate", "scatter_coordinate");
  // x=[2,2]，indices=[2,1]（index_depth=1），updates=[2,2] 与推导一致；indices 第二个坐标 5 越界
  builder.Input({2, 2}, {Symbol(0), Symbol(1), Symbol(2), Symbol(3)})
      .Input({2, 1}, {Symbol(0), Symbol(5)})
      .Input({2, 2}, {Symbol(10), Symbol(11), Symbol(12), Symbol(13)})
      .Outputs(1U);
  EXPECT_EQ(kernel(builder.Build()), UNSUPPORTED);
}

// Slice 的输出元素数超过符号值上限
TEST_F(SymbolicShapeInferCoverageST, SliceOutputSizeOverflow) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("Slice");
  ASSERT_NE(kernel, nullptr);
  KernelComputeContextBuilder builder("Slice", "slice_overflow");
  builder.Input({30, 30}, {Symbol(0), Symbol(1)})
      .Input({2}, {Symbol(0), Symbol(0)})
      .Input({2}, {Symbol(30), Symbol(30)})
      .Outputs(1U);
  EXPECT_EQ(kernel(builder.Build()), UNSUPPORTED);
}

// Slice 计算出的源下标超出符号值范围
TEST_F(SymbolicShapeInferCoverageST, SliceSourceIndexOutOfRange) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("Slice");
  ASSERT_NE(kernel, nullptr);
  KernelComputeContextBuilder builder("Slice", "slice_source_index");
  // x=[2,2] 只给 3 个符号值，切片取满 4 个元素 -> 第 4 个下标越界
  builder.Input({2, 2}, {Symbol(0), Symbol(1), Symbol(2)})
      .Input({2}, {Symbol(0), Symbol(0)})
      .Input({2}, {Symbol(2), Symbol(2)})
      .Outputs(1U);
  EXPECT_EQ(kernel(builder.Build()), UNSUPPORTED);
}

// 构造一个 Data 节点，用于校验 NeedSymbolizeValueDataNode 的尺寸准入
NodePtr CreateDataNode(const std::vector<int64_t> &dims, DataType dtype) {
  auto op_desc = ComGraphMakeShared<OpDesc>("data", "Data");
  if (op_desc == nullptr) {
    return nullptr;
  }
  (void)op_desc->AddOutputDesc(GeTensorDesc(GeShape(dims), FORMAT_ND, dtype));
  (void)op_desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, dtype));
  const auto graph = ComGraphMakeShared<ComputeGraph>("need_symbolize_value_graph");
  if (graph == nullptr) {
    return nullptr;
  }
  return graph->AddNode(op_desc);
}

// data 节点的元素数超过符号化上限
TEST_F(SymbolicShapeInferCoverageST, NeedSymbolizeValueExceedSizeLimit) {
  const auto data_node = CreateDataNode({1024, 1024}, DT_INT32);
  ASSERT_NE(data_node, nullptr);
  EXPECT_FALSE(SymbolicInferUtil::NeedSymbolizeValueDataNode(data_node.get()));
}

// data 节点输出 shape 的维乘积溢出
TEST_F(SymbolicShapeInferCoverageST, NeedSymbolizeValueShapeSizeOverflow) {
  const auto data_node = CreateDataNode({INT64_MAX, 2}, DT_INT32);
  ASSERT_NE(data_node, nullptr);
  EXPECT_FALSE(SymbolicInferUtil::NeedSymbolizeValueDataNode(data_node.get()));
}

// BNTrainingReduce 的 origin format 不在支持列表内
TEST_F(SymbolicShapeInferCoverageST, BNTrainingReduceInvalidOriginFormat) {
  const auto infer = GetInferFunc("BNTrainingReduce");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("BNTrainingReduce", "bn_reduce_format");
  (void)builder.AddInputDescWithFormat("x", FORMAT_NC);
  builder.Input(gert::SymbolShape({Symbol("n"), Symbol("c"), Symbol("h"), Symbol("w")})).Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), GRAPH_FAILED);
}

// SparseToDense 的 output_shape dtype 不是 int32/int64
TEST_F(SymbolicShapeInferCoverageST, SparseToDenseInvalidDtype) {
  const auto infer = GetInferFunc("SparseToDense");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("SparseToDense", "sparse_to_dense_dtype");
  auto desc = builder.GetOrCreateOpDesc();
  (void)desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_INT32));
  (void)desc->AddInputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_FLOAT));
  (void)desc->AddOutputDesc(GeTensorDesc(GeShape(), FORMAT_ND, DT_FLOAT));
  builder.Input(gert::SymbolShape({Symbol(4)}))
      .InputWithValues(gert::SymbolShape({Symbol(2)}), {Symbol(3), Symbol(4)})
      .Outputs(1U);
  EXPECT_EQ(infer(builder.Build()), UNSUPPORTED);
}

// 输入含 0 维进入 zero tensor 路径，但 padding 让输出维度全非 0
TEST_F(SymbolicShapeInferCoverageST, Conv2DZeroTensorDimsNotZero) {
  const auto infer = GetInferFunc("Conv2D");
  ASSERT_NE(infer, nullptr);
  Conv2DAttrValues attrs;
  attrs.pads = {1, 1, 1, 1};
  InferContextBuilder builder("Conv2D", "conv2d_zero_tensor");
  SetupConv2DContext(builder, attrs, FORMAT_NCHW, FORMAT_NCHW);
  builder.Input(gert::SymbolShape({Symbol(1), Symbol(4), Symbol(0), Symbol(8)}))
      .Input(gert::SymbolShape({Symbol(8), Symbol(4), Symbol(1), Symbol(1)}))
      .Outputs(2U);
  EXPECT_EQ(infer(builder.Build()), PARAM_INVALID);
}

TEST_F(SymbolicShapeInferCoverageST, RotaryMulSymbolShape) {
  const auto infer = GetInferFunc("RotaryMul");
  ASSERT_NE(infer, nullptr);
  const gert::SymbolShape x({Symbol(2), Symbol(16), Symbol(64)});
  InferContextBuilder builder("RotaryMul", "rotary_mul");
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
  auto context = builder.Input(value).Input(value).Input(value).Input(beta).Input(state).Outputs(2U).Build();
  ASSERT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(*context->GetOutputSymbolShape(0), value);
  EXPECT_EQ(*context->GetOutputSymbolShape(1), state);
}

TEST_F(SymbolicShapeInferCoverageST, ApplyRotaryPosEmbHintedBroadcast) {
  const auto infer = GetInferFunc("ApplyRotaryPosEmb");
  ASSERT_NE(infer, nullptr);
  ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
  ShapeEnvGuarder guarder(&shape_env);
  const auto b = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 0));
  const auto cos_b = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(2, 0));
  const auto s = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(0, 2));
  const auto d = shape_env.CreateSymbol(16, MakeShared<InputShapeSource>(0, 3));
  const auto rd = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(2, 3));
  InferContextBuilder builder("ApplyRotaryPosEmb", "apply_rotary_hinted_broadcast");
  auto *context = builder.Input(gert::SymbolShape({b, Symbol(4), s, d}))
                      .Input(gert::SymbolShape({b, Symbol(5), s, d}))
                      .Input(gert::SymbolShape({cos_b, Symbol(1), s, rd}))
                      .Input(gert::SymbolShape({cos_b, Symbol(1), s, rd}))
                      .Outputs(2U)
                      .Build();
  ASSERT_NE(context, nullptr);
  EXPECT_EQ(infer(context), GRAPH_SUCCESS);
  EXPECT_EQ(*context->GetOutputSymbolShape(0), gert::SymbolShape({cos_b, Symbol(4), s, d}));
  EXPECT_EQ(*context->GetOutputSymbolShape(1), gert::SymbolShape({cos_b, Symbol(5), s, d}));
}

TEST_F(SymbolicShapeInferCoverageST, ApplyRotaryPosEmbHintFailures) {
  const auto infer = GetInferFunc("ApplyRotaryPosEmb");
  ASSERT_NE(infer, nullptr);
  {
    InferContextBuilder builder("ApplyRotaryPosEmb", "apply_rotary_without_hint");
    auto *context = builder.Input(gert::SymbolShape({Symbol(2)}))
                        .Input(gert::SymbolShape({Symbol(2)}))
                        .Input(gert::SymbolShape({Symbol("rd_without_hint")}))
                        .Input(gert::SymbolShape({Symbol("rd_without_hint")}))
                        .Outputs(2U)
                        .Build();
    ASSERT_NE(context, nullptr);
    EXPECT_EQ(infer(context), UNSUPPORTED);
  }
  ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
  ShapeEnvGuarder guarder(&shape_env);
  const auto d = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 3));
  const auto rd = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(2, 3));
  InferContextBuilder builder("ApplyRotaryPosEmb", "apply_rotary_hint_mismatch");
  auto *context = builder.Input(gert::SymbolShape({d}))
                      .Input(gert::SymbolShape({d}))
                      .Input(gert::SymbolShape({rd}))
                      .Input(gert::SymbolShape({rd}))
                      .Outputs(2U)
                      .Build();
  ASSERT_NE(context, nullptr);
  EXPECT_EQ(infer(context), UNSUPPORTED);
}

TEST_F(SymbolicShapeInferCoverageST, EinsumEllipsisBroadcastMismatch) {
  const auto infer = GetInferFunc("Einsum");
  ASSERT_NE(infer, nullptr);
  InferContextBuilder builder("Einsum", "einsum_ellipsis_broadcast_mismatch");
  auto desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("equation");
  desc->AppendIrAttrName("N");
  AttrUtils::SetStr(desc, "equation", "...a,...a->...a");
  AttrUtils::SetInt(desc, "N", 2);
  auto *context = builder.Input(gert::SymbolShape({Symbol(3), Symbol("s0")}))
                      .Input(gert::SymbolShape({Symbol(4), Symbol("s0")}))
                      .Outputs(1U)
                      .Build();
  ASSERT_NE(context, nullptr);
  EXPECT_EQ(infer(context), PARAM_INVALID);
}

TEST_F(SymbolicShapeInferCoverageST, ModValidationAndGuards) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("Mod");
  ASSERT_NE(kernel, nullptr);
  ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
  ShapeEnvGuarder guarder(&shape_env);
  const auto negative = shape_env.CreateSymbol(-1, MakeShared<InputShapeSource>(0, 0));
  const auto zero = shape_env.CreateSymbol(0, MakeShared<InputShapeSource>(1, 0));
  const auto seven = shape_env.CreateSymbol(7, MakeShared<InputShapeSource>(0, 1));
  const auto two = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(1, 1));
  const auto run = [&kernel](const Expression &lhs, const Expression &rhs) {
    KernelComputeContextBuilder builder("Mod", "mod_validation");
    auto *context = builder.Input({1}, {lhs}).Input({1}, {rhs}).TensorOutputs(1U).Build();
    return context == nullptr ? GRAPH_FAILED : kernel(context);
  };
  EXPECT_EQ(run(Symbol(-1), Symbol(1)), UNSUPPORTED);
  EXPECT_EQ(run(Symbol(1), Symbol(0)), UNSUPPORTED);
  EXPECT_EQ(run(negative, Symbol(1)), UNSUPPORTED);
  EXPECT_EQ(run(Symbol(1), zero), UNSUPPORTED);
  EXPECT_EQ(run(seven, two), GRAPH_SUCCESS);
  EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Ge(seven, kSymbolZero)));
  EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Gt(two, kSymbolZero)));
  EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), 2U);
}

TEST_F(SymbolicShapeInferCoverageST, SelectConditionBranches) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("Select");
  ASSERT_NE(kernel, nullptr);
  ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
  ShapeEnvGuarder guarder(&shape_env);
  const auto hinted = shape_env.CreateSymbol(1, MakeShared<InputShapeSource>(0, 0));
  const auto same = Symbol("same");
  const std::vector<Expression> condition = {sym::Eq(Symbol(1), Symbol(1)), sym::Lt(hinted, Symbol(2)), hinted,
                                             Symbol("unused_condition")};
  const std::vector<Expression> x1 = {Symbol(7), Symbol(8), Symbol(9), same};
  const std::vector<Expression> x2 = {Symbol(70), Symbol(80), Symbol(90), same};
  KernelComputeContextBuilder builder("Select", "select_condition_branches");
  auto *context = builder.Input({4}, condition).Input({4}, x1).Input({4}, x2).TensorOutputs(1U).Build();
  ASSERT_NE(context, nullptr);
  ASSERT_EQ(kernel(context), GRAPH_SUCCESS);
  const auto output = context->GetOutputSymbolTensor(0U);
  ASSERT_NE(output, nullptr);
  EXPECT_EQ(SymbolicInferUtil::GetSymbolicValues(*output), x1);
  EXPECT_EQ(shape_env.GetAllSymbolCheckInfos().size(), 2U);
}

TEST_F(SymbolicShapeInferCoverageST, SelectConditionWithoutHint) {
  const auto kernel = SymbolicKernelFactory::GetInstance().Create("Select");
  ASSERT_NE(kernel, nullptr);
  ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
  ShapeEnvGuarder guarder(&shape_env);
  KernelComputeContextBuilder builder("Select", "select_condition_without_hint");
  auto *context = builder.Input({1}, {sym::Lt(Symbol("a"), Symbol("b"))})
                      .Input({1}, {Symbol(1)})
                      .Input({1}, {Symbol(2)})
                      .TensorOutputs(1U)
                      .Build();
  ASSERT_NE(context, nullptr);
  EXPECT_EQ(kernel(context), UNSUPPORTED);
  EXPECT_TRUE(shape_env.GetAllSymbolCheckInfos().empty());
}

gert::InferSymbolContext *BuildStridedSliceContext(InferContextBuilder &builder, const gert::SymbolShape &x_shape,
                                                   const std::vector<Expression> &begin,
                                                   const std::vector<Expression> &end,
                                                   const std::vector<Expression> &strides, int64_t begin_mask = 0L,
                                                   int64_t end_mask = 0L, int64_t shrink_mask = 0L) {
  OpDescPtr desc = builder.GetOrCreateOpDesc();
  desc->AppendIrAttrName("start_mask");
  desc->AppendIrAttrName("end_mask");
  desc->AppendIrAttrName("ellipsis_mask");
  desc->AppendIrAttrName("new_axis_mask");
  desc->AppendIrAttrName("shrink_axis_mask");
  (void)AttrUtils::SetInt(desc, "start_mask", begin_mask);
  (void)AttrUtils::SetInt(desc, "end_mask", end_mask);
  (void)AttrUtils::SetInt(desc, "ellipsis_mask", 0L);
  (void)AttrUtils::SetInt(desc, "new_axis_mask", 0L);
  (void)AttrUtils::SetInt(desc, "shrink_axis_mask", shrink_mask);
  const gert::SymbolShape begin_shape({Symbol(begin.size())});
  const gert::SymbolShape end_shape({Symbol(end.size())});
  const gert::SymbolShape stride_shape({Symbol(strides.size())});
  return builder.Input(x_shape)
      .InputWithValues(begin_shape, begin)
      .InputWithValues(end_shape, end)
      .InputWithValues(stride_shape, strides)
      .Outputs(1U)
      .Build();
}

TEST_F(SymbolicShapeInferCoverageST, StridedSliceConstClampEquality) {
  const auto infer = GetInferFunc("StridedSlice");
  ASSERT_NE(infer, nullptr);
  const auto run_const = [&infer](const Expression &dim, const Expression &begin, const Expression &end,
                                  const Expression &expected) {
    InferContextBuilder builder("StridedSlice", "slice_const_clamp");
    gert::InferSymbolContext *ctx =
        BuildStridedSliceContext(builder, gert::SymbolShape({dim}), {begin}, {end}, {Symbol(1)});
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(infer(ctx), GRAPH_SUCCESS);
    EXPECT_EQ(ctx->GetOutputSymbolShape(0U)->GetDim(0U), expected);
  };
  run_const(Symbol(4), Symbol(-10), Symbol(4), Symbol(4));
  run_const(Symbol(4), Symbol(10), Symbol(10), Symbol(0));
  run_const(Symbol(8), Symbol(-6), Symbol(4), Symbol(2));

  const auto run_sym = [&infer](int64_t dim_hint, const Expression &begin, const Expression &end, int64_t end_mask,
                                const Expression &expected_guard, const Expression &unexpected_guard) {
    ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
    ShapeEnvGuarder guarder(&shape_env);
    const Expression s0 = shape_env.CreateSymbol(dim_hint, MakeShared<InputShapeSource>(0, 0));
    InferContextBuilder builder("StridedSlice", "slice_dyn_clamp");
    gert::InferSymbolContext *ctx =
        BuildStridedSliceContext(builder, gert::SymbolShape({s0}), {begin}, {end}, {Symbol(1)}, 0L, end_mask, 0L);
    ASSERT_NE(ctx, nullptr);
    ASSERT_EQ(infer(ctx), GRAPH_SUCCESS);
    const Expression g_expect = expected_guard.Replace({{Symbol("s0"), s0}});
    const Expression g_unexpect = unexpected_guard.Replace({{Symbol("s0"), s0}});
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(g_expect));
    EXPECT_FALSE(shape_env.HasSymbolCheckInfo(g_unexpect));
  };
  const Expression s0_ph = Symbol("s0");
  run_sym(4, Symbol(-8), Symbol(4), 1L, sym::Le(s0_ph - Symbol(8), Symbol(0)), sym::Lt(s0_ph - Symbol(8), Symbol(0)));
  run_sym(8, Symbol(-2), Symbol(4), 1L, sym::Le(Symbol(0), s0_ph - Symbol(2)), sym::Lt(Symbol(0), s0_ph - Symbol(2)));
  run_sym(4, Symbol(8), Symbol(4), 1L, sym::Le(s0_ph, Symbol(8)), sym::Lt(s0_ph, Symbol(8)));
  run_sym(10, Symbol(0), Symbol(5), 0L, sym::Le(Symbol(5), s0_ph), sym::Lt(Symbol(5), s0_ph));
}

TEST_F(SymbolicShapeInferCoverageST, StridedSliceSymbolicIndexClampEquality) {
  const auto infer = GetInferFunc("StridedSlice");
  ASSERT_NE(infer, nullptr);
  {
    ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
    ShapeEnvGuarder guarder(&shape_env);
    const Expression s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
    const Expression s1 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(1, 0));
    InferContextBuilder b_up("StridedSlice", "slice_sym_upper");
    gert::InferSymbolContext *c_up =
        BuildStridedSliceContext(b_up, gert::SymbolShape({s0}), {s1}, {Symbol(4)}, {Symbol(1)}, 0L, 1L, 0L);
    ASSERT_NE(c_up, nullptr);
    ASSERT_EQ(infer(c_up), GRAPH_SUCCESS);
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(s0, s1)));
    EXPECT_FALSE(shape_env.HasSymbolCheckInfo(sym::Lt(s0, s1)));
  }
  {
    ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
    ShapeEnvGuarder guarder(&shape_env);
    const Expression s0 = shape_env.CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
    const Expression s1 = shape_env.CreateSymbol(-8, MakeShared<InputShapeSource>(1, 0));
    InferContextBuilder b_low("StridedSlice", "slice_sym_lower");
    gert::InferSymbolContext *c_low =
        BuildStridedSliceContext(b_low, gert::SymbolShape({s0}), {s1}, {Symbol(4)}, {Symbol(1)}, 0L, 1L, 0L);
    ASSERT_NE(c_low, nullptr);
    ASSERT_EQ(infer(c_low), GRAPH_SUCCESS);
    EXPECT_TRUE(shape_env.HasSymbolCheckInfo(sym::Le(s0 + s1, Symbol(0))));
    EXPECT_FALSE(shape_env.HasSymbolCheckInfo(sym::Lt(s0 + s1, Symbol(0))));
  }
}

TEST_F(SymbolicShapeInferCoverageST, StridedSliceMaskPrecedence) {
  const auto infer = GetInferFunc("StridedSlice");
  ASSERT_NE(infer, nullptr);
  ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
  ShapeEnvGuarder guarder(&shape_env);
  const Expression s0 = shape_env.CreateSymbol(10, MakeShared<InputShapeSource>(0, 0));
  const Expression s1 = shape_env.CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));
  const Expression s2 = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(2, 0));
  InferContextBuilder b_pos("StridedSlice", "slice_mask_pos");
  gert::InferSymbolContext *c_pos =
      BuildStridedSliceContext(b_pos, gert::SymbolShape({s0}), {s1}, {s2}, {Symbol(1)}, 1L, 1L, 0L);
  ASSERT_NE(c_pos, nullptr);
  ASSERT_EQ(infer(c_pos), GRAPH_SUCCESS);
  EXPECT_EQ(c_pos->GetOutputSymbolShape(0U)->GetDim(0U), s0);
  InferContextBuilder b_neg("StridedSlice", "slice_mask_neg");
  gert::InferSymbolContext *c_neg =
      BuildStridedSliceContext(b_neg, gert::SymbolShape({s0}), {s1}, {s2}, {Symbol(-1)}, 1L, 1L, 0L);
  ASSERT_NE(c_neg, nullptr);
  ASSERT_EQ(infer(c_neg), GRAPH_SUCCESS);
  EXPECT_EQ(c_neg->GetOutputSymbolShape(0U)->GetDim(0U), s0);
  const std::string s1_name(s1.Str().get());
  const std::string s2_name(s2.Str().get());
  for (const auto &info : shape_env.GetAllSymbolCheckInfos()) {
    const std::string expr_str(info.expr.Str().get());
    EXPECT_EQ(expr_str.find(s1_name), std::string::npos);
    EXPECT_EQ(expr_str.find(s2_name), std::string::npos);
  }
  InferContextBuilder b_shrink("StridedSlice", "slice_shrink");
  gert::InferSymbolContext *c_shrink =
      BuildStridedSliceContext(b_shrink, gert::SymbolShape({s0}), {Symbol(0)}, {s2}, {Symbol(1)}, 0L, 0L, 1L);
  ASSERT_NE(c_shrink, nullptr);
  ASSERT_EQ(infer(c_shrink), GRAPH_SUCCESS);
  for (const auto &info : shape_env.GetAllSymbolCheckInfos()) {
    EXPECT_EQ(std::string(info.expr.Str().get()).find(s2_name), std::string::npos);
  }
}

TEST_F(SymbolicShapeInferCoverageST, StridedSliceSymbolicClampMissingHint) {
  const auto infer = GetInferFunc("StridedSlice");
  ASSERT_NE(infer, nullptr);
  ShapeEnvAttr shape_env(ShapeEnvSetting(false, DynamicMode::kDynamic));
  ShapeEnvGuarder guarder(&shape_env);
  const Expression s_pos = shape_env.CreateSymbol(8, MakeShared<InputShapeSource>(1, 0));
  const Expression s_neg = shape_env.CreateSymbol(-8, MakeShared<InputShapeSource>(2, 0));
  const Expression dim_no_hint = Symbol("dim_no_hint");
  InferContextBuilder b_up("StridedSlice", "slice_upper_no_hint");
  gert::InferSymbolContext *c_up =
      BuildStridedSliceContext(b_up, gert::SymbolShape({dim_no_hint}), {s_pos}, {Symbol(4)}, {Symbol(1)}, 0L, 1L, 0L);
  ASSERT_NE(c_up, nullptr);
  EXPECT_NE(infer(c_up), GRAPH_SUCCESS);
  InferContextBuilder b_low("StridedSlice", "slice_lower_no_hint");
  gert::InferSymbolContext *c_low =
      BuildStridedSliceContext(b_low, gert::SymbolShape({dim_no_hint}), {s_neg}, {Symbol(4)}, {Symbol(1)}, 0L, 1L, 0L);
  ASSERT_NE(c_low, nullptr);
  EXPECT_NE(infer(c_low), GRAPH_SUCCESS);
}

}  // namespace
}  // namespace ge
