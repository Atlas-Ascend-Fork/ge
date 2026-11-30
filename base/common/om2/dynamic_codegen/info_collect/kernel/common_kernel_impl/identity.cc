/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"

#include <sstream>

#include "common/checker.h"
#include "common/om2/dynamic_codegen/info_collect/common_collector_utils.h"

namespace gert {
namespace om2 {
namespace {
enum class IdentityKind { kShape, kPoint };

class IdentityKernelCodeBuilder : public KernelCodeBuilder {
 public:
  explicit IdentityKernelCodeBuilder(IdentityKind kind) : kind_(kind) {}

  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    const size_t count = context.input_chain_indices.size();
    GE_ASSERT_TRUE(context.output_chain_indices.size() == count);

    const bool is_point = kind_ == IdentityKind::kPoint;
    const auto policy = is_point ? OutputCreatePolicy::kGraphBound : OutputCreatePolicy::kCodegenImpl;
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, policy, false, info));
    input_indices_ = context.input_chain_indices;
    output_indices_ = context.output_chain_indices;
    shape_count_ = kind_ == IdentityKind::kShape ? count : 0U;

    std::vector<KernelInputPortInfo> inputs;
    std::vector<KernelInputPortInfo> outputs;
    inputs.reserve(count);
    outputs.reserve(count);
    for (size_t i = 0U; i < count; ++i) {
      const auto type = is_point ? Om2ValueType::kVoidPtr : Om2ValueType::kGertStorageShapePtr;
      inputs.push_back({"input_" + std::to_string(i), type});
      outputs.push_back({"output_" + std::to_string(i), type});
    }
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(context, inputs, info));
    return SetOutputPortInfos(context, outputs, info);
  }

  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }

  ge::graphStatus GenerateKernelCode(const std::string &function_symbol, std::string &code) const override {
    std::ostringstream out;
    out << "  aclError " << function_symbol << "() {\n";
    if (kind_ == IdentityKind::kPoint) {
      out << "    PointLightweightFromInputs(";
      EmitChainPairs(out, 0U, output_indices_.size());
      out << ");\n";
    } else {
      out << "    if (CopyLightweightIdentity(";
      EmitChainPairs(out, 0U, shape_count_);
      out << ") != kOk) { return kFailed; }\n";
    }
    out << "    return kOk;\n"
        << "  }\n";
    code = out.str();
    return ge::GRAPH_SUCCESS;
  }

  ge::graphStatus GenerateOutputsCreatorCode(std::string &code) const override {
    std::ostringstream out;
    out << "InitLightweightIdentityOutputs(";
    EmitOutputChains(out, 0U, shape_count_);
    out << ")";
    code = out.str();
    return ge::GRAPH_SUCCESS;
  }

 private:
  void EmitChainPairs(std::ostringstream &out, size_t begin, size_t end) const {
    out << "{";
    for (size_t i = begin; i < end; ++i) {
      out << (i == begin ? "" : ", ") << "{&chains_[" << input_indices_[i] << "U], &chains_[" << output_indices_[i]
          << "U]}";
    }
    out << "}";
  }

  void EmitOutputChains(std::ostringstream &out, size_t begin, size_t end) const {
    out << "{";
    for (size_t i = begin; i < end; ++i) {
      out << (i == begin ? "" : ", ") << "&chains_[" << output_indices_[i] << "U]";
    }
    out << "}";
  }

  IdentityKind kind_;
  size_t shape_count_ = 0U;
  std::vector<uint32_t> input_indices_;
  std::vector<uint32_t> output_indices_;
};

template <IdentityKind Kind>
class TypedIdentityKernelCodeBuilder final : public IdentityKernelCodeBuilder {
 public:
  TypedIdentityKernelCodeBuilder() : IdentityKernelCodeBuilder(Kind) {}
};

REGISTER_KERNEL_CODE_BUILDER("IdentityShape", TypedIdentityKernelCodeBuilder<IdentityKind::kShape>);
REGISTER_KERNEL_CODE_BUILDER("PointFromInputs", TypedIdentityKernelCodeBuilder<IdentityKind::kPoint>);
}  // namespace
}  // namespace om2
}  // namespace gert
