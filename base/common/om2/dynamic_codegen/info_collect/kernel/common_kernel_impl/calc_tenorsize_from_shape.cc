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

#include <algorithm>

#include "common/checker.h"
#include "common/om2/dynamic_codegen/info_collect/common_collector_utils.h"
#include "graph/types.h"

namespace gert {
namespace om2 {
namespace {
const KernelSourceRequirement kCalcRequirements[] = {
    RequireModelAsset("runtime/kernel/om2_dyn_calc_tensor_size.h"),
};

uint32_t GetTensorSizeShift(const ge::DataType dtype) {
  switch (dtype) {
    case ge::DT_INT8:
    case ge::DT_UINT8:
    case ge::DT_BOOL:
      return 0U;
    case ge::DT_FLOAT16:
    case ge::DT_BF16:
    case ge::DT_INT16:
    case ge::DT_UINT16:
      return 1U;
    case ge::DT_FLOAT:
    case ge::DT_INT32:
    case ge::DT_UINT32:
      return 2U;
    case ge::DT_DOUBLE:
    case ge::DT_INT64:
    case ge::DT_UINT64:
    case ge::DT_COMPLEX64:
      return 3U;
    case ge::DT_COMPLEX128:
      return 4U;
    default:
      return kInvalidProgramIndex;
  }
}

template <bool HasStorageShape, bool Aligned>
class CalcTensorSizeKernelCodeBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    GE_ASSERT_TRUE(context.input_chain_indices.size() == 2U);
    GE_ASSERT_TRUE(context.output_chain_indices.size() == 1U);
    GE_ASSERT_GRAPH_SUCCESS(InitKernelProgramInfo(context, OutputCreatePolicy::kGraphBound, false, info));
    const auto shape_type = HasStorageShape ? Om2ValueType::kGertStorageShapePtr : Om2ValueType::kGertShapePtr;
    GE_ASSERT_GRAPH_SUCCESS(
        SetInputPortInfos(context, {{"data_type", Om2ValueType::kGeDataType}, {"shape", shape_type}}, info));
    GE_ASSERT_GRAPH_SUCCESS(SetOutputPortInfos(context, {{"size", Om2ValueType::kUInt64T}}, info));

    const auto &restored = context.restored_const_input_indices;
    has_const_dtype_ = std::find(restored.cbegin(), restored.cend(), 0U) != restored.cend();
    dtype_ = ge::DT_UNDEFINED;
    shift_ = kInvalidProgramIndex;
    if (has_const_dtype_) {
      GE_ASSERT_TRUE(!context.input_chains.empty());
      dtype_ = context.input_chains[0U].GetValue<ge::DataType>();
      shift_ = GetTensorSizeShift(dtype_);
    }

    dtype_chain_ = context.input_chain_indices[0U];
    shape_chain_ = context.input_chain_indices[1U];
    size_chain_ = context.output_chain_indices[0U];
    return ge::GRAPH_SUCCESS;
  }

  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }

  std::vector<uint32_t> GetRestoreConstInputIndices() const override {
    return {0U};
  }

  bool IsConstInputOptional(uint32_t input_index) const override {
    return input_index == 0U;
  }

  ge::graphStatus DescribeKernel(CodegenKernelDesc &desc) const override {
    desc = {};
    const bool by_shift = has_const_dtype_ && shift_ != kInvalidProgramIndex;
    desc.helper = by_shift ? "CalcOm2TensorSizeByShift" : "CalcOm2TensorSizeGeneric";
    desc.chains = {shape_chain_, size_chain_};
    desc.needs_padding = Aligned;
    if (!Aligned) {
      desc.const_args.push_back(uint32_t{0U});
    }
    if (by_shift) {
      desc.const_args.push_back(shift_);
    } else if (has_const_dtype_) {
      desc.const_args.push_back(static_cast<int32_t>(dtype_));
    } else {
      desc.chains.push_back(dtype_chain_);
    }
    desc.const_args.push_back(HasStorageShape);
    desc.const_args.push_back(Aligned);
    desc.requirements = Require(kCalcRequirements);
    return IsValidKernelDesc(desc) && (shift_ == UINT32_MAX || shift_ < 64U) &&
                   (has_const_dtype_ || shift_ == UINT32_MAX)
               ? ge::GRAPH_SUCCESS
               : ge::GRAPH_PARAM_INVALID;
  }

 private:
  bool has_const_dtype_ = false;
  ge::DataType dtype_ = ge::DT_UNDEFINED;
  uint32_t shift_ = kInvalidProgramIndex;
  uint32_t dtype_chain_ = kInvalidProgramIndex;
  uint32_t shape_chain_ = kInvalidProgramIndex;
  uint32_t size_chain_ = kInvalidProgramIndex;
};

using CalcTensorSizeFromShape = CalcTensorSizeKernelCodeBuilder<false, true>;
using CalcTensorSizeFromStorage = CalcTensorSizeKernelCodeBuilder<true, true>;
using CalcUnalignedTensorSizeFromStorage = CalcTensorSizeKernelCodeBuilder<true, false>;

REGISTER_KERNEL_CODE_BUILDER("CalcTensorSizeFromShape", CalcTensorSizeFromShape);
REGISTER_KERNEL_CODE_BUILDER("CalcTensorSizeFromStorage", CalcTensorSizeFromStorage);
REGISTER_KERNEL_CODE_BUILDER("CalcUnalignedTensorSizeFromStorage", CalcUnalignedTensorSizeFromStorage);
}  // namespace
}  // namespace om2
}  // namespace gert
