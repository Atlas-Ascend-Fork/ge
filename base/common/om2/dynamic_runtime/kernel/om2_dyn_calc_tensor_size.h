/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_CALC_TENSOR_SIZE_H_
#define OM2_KERNEL_CALC_TENSOR_SIZE_H_

#include <limits>
#include "acl/acl_rt.h"
#include "exe_graph/runtime/kernel_context.h"
#include "exe_graph/runtime/storage_shape.h"
#include "graph/types.h"

#include "graph/utils/type_utils.h"

namespace om2 {
namespace {
static inline aclError PublishOm2TensorSize(uint64_t size, const uint64_t padding, const bool aligned,
                                            uint64_t &output) {
  if (aligned) {
    constexpr uint64_t kAlignment = 32U;
    constexpr uint64_t kMaxSize = std::numeric_limits<uint64_t>::max();
    if (size > kMaxSize - (kAlignment - 1U)) {
      return ACL_ERROR_FAILURE;
    }
    size = (size + kAlignment - 1U) & ~(kAlignment - 1U);
    if (size > kMaxSize - padding) {
      return ACL_ERROR_FAILURE;
    }
    size += padding;
    if (size == 0U) {
      size = kAlignment;
    }
  }
  output = size;
  return ACL_SUCCESS;
}

static inline const gert::Shape *GetOm2CalcShape(gert::Chain &chain, const bool storage) {
  if (storage) {
    const auto *shape = chain.GetPointer<gert::StorageShape>();
    return shape == nullptr ? nullptr : &shape->GetStorageShape();
  }
  return chain.GetPointer<gert::Shape>();
}

static inline aclError CalcOm2TensorSizeByShift(gert::Chain &shape_chain, gert::Chain &output_chain,
                                                const uint64_t padding, const uint32_t shift, const bool storage,
                                                const bool aligned) {
  const auto *shape = GetOm2CalcShape(shape_chain, storage);
  auto *output = output_chain.GetPointer<uint64_t>();
  if (shape == nullptr || output == nullptr || shift >= 64U) {
    return ACL_ERROR_FAILURE;
  }
  const auto elements = shape->GetShapeSize();
  if (OM2_UNLIKELY(elements < 0 || elements > (std::numeric_limits<int64_t>::max() >> shift))) {
    return ACL_ERROR_FAILURE;
  }
  return PublishOm2TensorSize(static_cast<uint64_t>(elements) << shift, padding, aligned, *output);
}

// Instantiate generic dtype dependencies only when a generic call is emitted.
template <typename = void>
static inline aclError CalcOm2TensorSizeGeneric(gert::Chain &shape_chain, gert::Chain &output_chain,
                                                const uint64_t padding, const int32_t dtype_value, const bool storage,
                                                const bool aligned) {
  const auto *shape = GetOm2CalcShape(shape_chain, storage);
  auto *output = output_chain.GetPointer<uint64_t>();
  if (shape == nullptr || output == nullptr) {
    return ACL_ERROR_FAILURE;
  }
  const auto elements = shape->GetShapeSize();
  if (elements < 0) {
    return ACL_ERROR_FAILURE;
  }
  const auto dtype = static_cast<ge::DataType>(dtype_value);
  if (aligned && dtype == ge::DT_STRING) {
    uint32_t width = 0U;
    if (!ge::TypeUtils::GetDataTypeLength(dtype, width) ||
        (width != 0U && elements > std::numeric_limits<int64_t>::max() / width)) {
      return ACL_ERROR_FAILURE;
    }
    return PublishOm2TensorSize(static_cast<uint64_t>(elements) * width, padding, aligned, *output);
  }
  const auto size = ge::GetSizeInBytes(elements, dtype);
  return size < 0 ? ACL_ERROR_FAILURE : PublishOm2TensorSize(static_cast<uint64_t>(size), padding, aligned, *output);
}

template <typename = void>
static inline aclError CalcOm2TensorSizeGeneric(gert::Chain &shape, gert::Chain &output, gert::Chain &dtype,
                                                const uint64_t padding, const bool storage, const bool aligned) {
  return CalcOm2TensorSizeGeneric(shape, output, padding, static_cast<int32_t>(dtype.GetValue<ge::DataType>()), storage,
                                  aligned);
}
}  // namespace
}  // namespace om2
#endif  // OM2_KERNEL_CALC_TENSOR_SIZE_H_
