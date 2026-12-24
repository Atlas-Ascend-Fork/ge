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
constexpr KernelSourceRequirement kCopyFlowSizesRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_copy_flow.h"),
};
constexpr OutputInitializerDesc kCopyFlowSizesInitializer{"InitCopyFlowSizesOutput",
                                                          Require(kCopyFlowSizesRequirements), false};
constexpr KernelSourceRequirement kCopyFlowTensorRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_copy_flow.h"),
    RequireRuntimeDefine("OM2_RUNTIME_GERT_TENSOR_DATA"),
};
constexpr OutputInitializerDesc kCopyFlowTensorInitializer{"InitCopyFlowTensorOutput",
                                                           Require(kCopyFlowTensorRequirements), true};

constexpr OutputInitializerDesc kCopyFlowAllocInitializer{"InitCopyFlowAllocOutput",
                                                          Require(kCopyFlowTensorRequirements), false};
enum class CopyFlowStage { kCalcSizes, kPrepare };

class SplitCopyFlowKernelCodeBuilder : public KernelCodeBuilder {
 public:
  explicit SplitCopyFlowKernelCodeBuilder(const CopyFlowStage stage) : stage_(stage) {}

  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    int64_t count = 0;
    GE_ASSERT_TRUE(ge::AttrUtils::GetInt(context.node.GetOpDescBarePtr(), "copy_flow_count", count));
    GE_ASSERT_TRUE(count > 0);
    const size_t copies = static_cast<size_t>(count);
    const size_t prefix = stage_ == CopyFlowStage::kCalcSizes ? 2U : 4U;
    const size_t input_count = context.input_chain_indices.size();
    GE_ASSERT_TRUE(input_count >= prefix);
    GE_ASSERT_TRUE(((input_count - prefix) % 4U == 0U) && ((input_count - prefix) / 4U == copies));
    const size_t output_count = stage_ == CopyFlowStage::kCalcSizes ? 1U : copies;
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
    for (size_t i = 0U; i < copies; ++i) {
      const auto suffix = std::to_string(i);
      inputs.insert(inputs.end(), {{"address_" + suffix, Om2ValueType::kGertTensorDataPtr},
                                   {"length_" + suffix, Om2ValueType::kSizeT},
                                   {"shape_" + suffix, Om2ValueType::kGertStorageShapePtr},
                                   {"data_type_" + suffix, Om2ValueType::kGeDataType}});
    }
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(context, inputs, info));
    GE_ASSERT_GRAPH_SUCCESS(SetOutputPorts(context, output_count, info));
    output_init_ = (stage_ == CopyFlowStage::kCalcSizes)
                       ? OutputInitSpec{&kCopyFlowSizesInitializer, context.output_chain_indices[0U], copies}
                       : OutputInitSpec{&kCopyFlowTensorInitializer, 0U, 0U};
    return ge::GRAPH_SUCCESS;
  }

  OutputInitSpec GetOutputInitSpec() const override {
    return output_init_;
  }

 private:
  CopyFlowStage stage_;
  OutputInitSpec output_init_;
};

class AllocCopyFlowHbmKernelCodeBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    int64_t count = 0;
    GE_ASSERT_TRUE(ge::AttrUtils::GetInt(context.node.GetOpDescBarePtr(), "copy_flow_count", count));
    GE_ASSERT_TRUE(count > 0);
    GE_ASSERT_TRUE(context.output_chain_indices.size() == 1U);
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kCodegenImpl, false, info));
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(
        context,
        {{"allocator", Om2ValueType::kGertAllocatorPtr}, {"sizes", Om2ValueType::kTypedContinuousVectorSizeTPtr}},
        info));
    GE_ASSERT_GRAPH_SUCCESS(SetOutputPorts(context, 1U, info));
    const uint32_t index = context.output_chain_indices[0U];
    output_init_ = (index == kInvalidProgramIndex)
                       ? OutputInitSpec{}
                       : OutputInitSpec{&kCopyFlowAllocInitializer, index, static_cast<size_t>(count)};
    return ge::GRAPH_SUCCESS;
  }

  OutputInitSpec GetOutputInitSpec() const override {
    return output_init_;
  }

 private:
  OutputInitSpec output_init_;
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
