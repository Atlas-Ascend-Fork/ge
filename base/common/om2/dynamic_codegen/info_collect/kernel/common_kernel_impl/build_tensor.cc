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

namespace gert {
namespace om2 {
namespace {
constexpr KernelSourceRequirement kRefTensorRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_identity_ref.h"),
    RequireRuntimeDefine("OM2_RUNTIME_GERT_TENSOR_DATA"),
};
constexpr OutputInitializerDesc kRefTensorInitializer{"InitRefTensorOutput", Require(kRefTensorRequirements), false};
const KernelSourceRequirement kBuildRefRequirements[] = {
    RequireRuntimeAsset("runtime/kernel/om2_dyn_identity_ref.h"),
    RequireRuntimeDefine("OM2_RUNTIME_BUILD_REF"),
    RequireRuntimeDefine("OM2_RUNTIME_GERT_TENSOR_DATA"),
};

class BuildRefTensorKernelCodeBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    GE_ASSERT_TRUE(context.input_chain_indices.size() == 3U && context.output_chain_indices.size() == 1U);
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kCodegenImpl, false, info));
    GE_ASSERT_GRAPH_SUCCESS(SetInputPortInfos(context,
                                              {{"shape", Om2ValueType::kGertStorageShapePtr},
                                               {"tensor_data", Om2ValueType::kGertTensorDataPtr},
                                               {"tensor_attr", Om2ValueType::kGertBuildTensorAttrPtr}},
                                              info));
    GE_ASSERT_GRAPH_SUCCESS(SetOutputPortInfos(context, {{"tensor", Om2ValueType::kGertTensorPtr}}, info));
    shape_index_ = context.input_chain_indices[0U];
    data_index_ = context.input_chain_indices[1U];
    attr_index_ = context.input_chain_indices[2U];
    tensor_index_ = context.output_chain_indices[0U];
    return ge::GRAPH_SUCCESS;
  }

  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }

  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    desc = {};
    desc.helper = "BuildLightweightRefTensor";
    desc.chains = {shape_index_, data_index_, attr_index_, tensor_index_};
    desc.requirements = Require(kBuildRefRequirements);
    return IsValidKernelDesc(desc) ? ge::GRAPH_SUCCESS : ge::GRAPH_PARAM_INVALID;
  }

  OutputInitSpec GetOutputInitSpec() const override {
    if (tensor_index_ == kInvalidProgramIndex) {
      return {};
    }
    return {&kRefTensorInitializer, tensor_index_, 0U};
  }

 private:
  uint32_t shape_index_ = kInvalidProgramIndex;
  uint32_t data_index_ = kInvalidProgramIndex;
  uint32_t attr_index_ = kInvalidProgramIndex;
  uint32_t tensor_index_ = kInvalidProgramIndex;
};

REGISTER_KERNEL_CODE_BUILDER("BuildRefTensor", BuildRefTensorKernelCodeBuilder);
}  // namespace
}  // namespace om2
}  // namespace gert
