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
#include <utility>

#include "common/checker.h"
#include "common/om2/dynamic_codegen/info_collect/common_collector_utils.h"
#include "common/om2/om2_kernel_binary_utils.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "framework/common/taskdown_common.h"
#include "graph/def_types.h"
#include "graph/op_kernel_bin.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/math_util.h"
#include "graph/utils/type_utils.h"

namespace gert {
namespace om2 {
namespace {
enum class CopyFlowStage { kCalcSizes, kPrepare };

class SplitCopyFlowKernelCodeBuilder : public KernelCodeBuilder {
 public:
  explicit SplitCopyFlowKernelCodeBuilder(const CopyFlowStage stage) : stage_(stage) {}

  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    int64_t count = 0;
    GE_ASSERT_TRUE(ge::AttrUtils::GetInt(context.node.GetOpDescBarePtr(), "copy_flow_count", count));
    GE_ASSERT_TRUE(count > 0);
    count_ = static_cast<size_t>(count);
    const size_t prefix = stage_ == CopyFlowStage::kCalcSizes ? 2U : 4U;
    const size_t input_count = context.input_chain_indices.size();
    GE_ASSERT_TRUE(input_count >= prefix);
    GE_ASSERT_TRUE(((input_count - prefix) % 4U == 0U) && ((input_count - prefix) / 4U == count_));
    const size_t output_count = stage_ == CopyFlowStage::kCalcSizes ? 1U : count_;
    GE_ASSERT_TRUE(context.output_chain_indices.size() == output_count);
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kCodegenImpl, false, info));
    std::vector<KernelInputPortInfo> inputs = {{"inputs_num", Om2ValueType::kSizeT}};
    if (stage_ == CopyFlowStage::kCalcSizes) {
      inputs.push_back({"rt_arg", Om2ValueType::kGertRtKernelLaunchArgsExPtr});
    } else {
      inputs.push_back({"inputs_index", Om2ValueType::kGertContinuousVectorVectorInt32Ptr});
      inputs.push_back({"rt_arg", Om2ValueType::kGertRtKernelLaunchArgsExPtr});
      inputs.push_back({"allocated_addrs", Om2ValueType::kGertTensorDataVectorPtr});
    }
    for (size_t i = 0U; i < count_; ++i) {
      const auto suffix = std::to_string(i);
      inputs.insert(inputs.end(), {{"address_" + suffix, Om2ValueType::kGertTensorDataPtr},
                                   {"length_" + suffix, Om2ValueType::kSizeT},
                                   {"shape_" + suffix, Om2ValueType::kGertStorageShapePtr},
                                   {"data_type_" + suffix, Om2ValueType::kGeDataType}});
    }
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(context, inputs, info));
    output_indices_ = context.output_chain_indices;
    return SetOutputPortNames(context, MakeIndexedPortNames("copy_flow_output_", output_count), info);
  }

  ge::graphStatus GenerateOutputsCreatorCode(std::string &code) const override {
    GE_ASSERT_TRUE(!output_indices_.empty());
    std::ostringstream ss;
    if (stage_ == CopyFlowStage::kCalcSizes) {
      ss << "InitCopyFlowSizesOutput(chains_[" << output_indices_[0U] << "U], " << count_ << "U)";
    } else {
      ss << "InitCopyFlowTensorOutputs({";
      for (size_t i = 0U; i < output_indices_.size(); ++i) {
        ss << (i == 0U ? "" : ", ") << "&chains_[" << output_indices_[i] << "U]";
      }
      ss << "})";
    }
    code = ss.str();
    return ge::GRAPH_SUCCESS;
  }

 private:
  CopyFlowStage stage_;
  size_t count_{0U};
  std::vector<uint32_t> output_indices_;
};

class AllocCopyFlowHbmKernelCodeBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    int64_t count = 0;
    GE_ASSERT_TRUE(ge::AttrUtils::GetInt(context.node.GetOpDescBarePtr(), "copy_flow_count", count));
    GE_ASSERT_TRUE(count > 0);
    count_ = static_cast<size_t>(count);
    GE_ASSERT_TRUE(context.output_chain_indices.size() == 1U);
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kCodegenImpl, false, info));
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(
        context,
        {{"allocator", Om2ValueType::kGertAllocatorPtr}, {"sizes", Om2ValueType::kTypedContinuousVectorSizeTPtr}},
        info));
    output_index_ = context.output_chain_indices[0U];
    return SetOutputPortNames(context, {"allocated_addrs"}, info);
  }

  ge::graphStatus GenerateOutputsCreatorCode(std::string &code) const override {
    GE_ASSERT_TRUE(output_index_ != kInvalidProgramIndex);
    code = "InitCopyFlowAllocOutput(chains_[" + std::to_string(output_index_) + "U], " + std::to_string(count_) + "U)";
    return ge::GRAPH_SUCCESS;
  }

 private:
  size_t count_{0U};
  uint32_t output_index_{kInvalidProgramIndex};
};

class CalcCopyFlowSizesBuilder final : public SplitCopyFlowKernelCodeBuilder {
 public:
  CalcCopyFlowSizesBuilder() : SplitCopyFlowKernelCodeBuilder(CopyFlowStage::kCalcSizes) {}
};
class PrepareCopyFlowResultBuilder final : public SplitCopyFlowKernelCodeBuilder {
 public:
  PrepareCopyFlowResultBuilder() : SplitCopyFlowKernelCodeBuilder(CopyFlowStage::kPrepare) {}
};
REGISTER_KERNEL_CODE_BUILDER("CalcCopyFlowAllocSizes", CalcCopyFlowSizesBuilder);
REGISTER_KERNEL_CODE_BUILDER("PrepareCopyFlowResult", PrepareCopyFlowResultBuilder);
REGISTER_KERNEL_CODE_BUILDER("AllocCopyFlowHbm", AllocCopyFlowHbmKernelCodeBuilder);
}  // namespace
}  // namespace om2
}  // namespace gert
