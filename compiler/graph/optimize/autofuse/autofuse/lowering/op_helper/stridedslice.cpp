/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <limits>
#include <numeric>
#include "common/util/mem_utils.h"
#include "common/checker.h"
#include "graph/compute_graph.h"
#include "graph/symbolizer/symbolic_utils.h"
#include "exe_graph/runtime/infer_symbol_context.h"
#include "register/op_impl_registry.h"

#include "stridedslice.h"

namespace ge {
namespace {
// 负索引归一化后恒小于 input_dim，仅需下界裁剪
Expression ClampLowerZero(const Expression &index) {
  if (SymbolicUtils::StaticCheckLe(index, Symbol(0)) == TriBool::kTrue) {
    return Symbol(0);
  }
  if (SymbolicUtils::StaticCheckLe(Symbol(0), index) == TriBool::kTrue) {
    return index;
  }
  int64_t index_hint = 0L;
  if (index.GetHint(index_hint) && index_hint < 0L) {
    return EXPECT_SYMBOL_LE(index, Symbol(0)) ? Symbol(0) : index;
  }
  return EXPECT_SYMBOL_LE(Symbol(0), index) ? index : Symbol(0);
}

// 非负索引恒不小于 0，仅需上界裁剪
Expression ClampUpperDim(const Expression &index, const Expression &input_dim) {
  if (SymbolicUtils::StaticCheckLe(index, input_dim) == TriBool::kTrue) {
    return index;
  }
  if (SymbolicUtils::StaticCheckLe(input_dim, index) == TriBool::kTrue) {
    return input_dim;
  }
  int64_t index_hint = 0L;
  int64_t dim_hint = 0L;
  if (index.GetHint(index_hint) && input_dim.GetHint(dim_hint) && index_hint < dim_hint) {
    return EXPECT_SYMBOL_LE(index, input_dim) ? index : input_dim;
  }
  return EXPECT_SYMBOL_LE(input_dim, index) ? input_dim : index;
}

Expression NormalizeAndClampStartIndex(const Expression &start_index, const Expression &input_dim) {
  const TriBool lt_zero = SymbolicUtils::StaticCheckLt(start_index, Symbol(0));
  const bool is_negative =
      lt_zero == TriBool::kTrue || (lt_zero == TriBool::kUnknown && EXPECT_SYMBOL_LT(start_index, Symbol(0)));
  if (is_negative) {
    return ClampLowerZero(start_index + input_dim);
  }
  return ClampUpperDim(start_index, input_dim);
}

// 截断超出 slice spec 长度的高位 mask，并消除 new_axis_mask/shrink_axis_mask 与 ellipsis_mask 的位冲突
void HandleMaskConflict(StridedSliceMaskAttr &mask_attr, size_t spec_size) {
  const uint64_t spec_mask = spec_size >= 64U ? std::numeric_limits<uint64_t>::max() : ((1ULL << spec_size) - 1ULL);
  mask_attr.begin_mask = static_cast<int64_t>(static_cast<uint64_t>(mask_attr.begin_mask) & spec_mask);
  mask_attr.end_mask = static_cast<int64_t>(static_cast<uint64_t>(mask_attr.end_mask) & spec_mask);
  mask_attr.ellipsis_mask = static_cast<int64_t>(static_cast<uint64_t>(mask_attr.ellipsis_mask) & spec_mask);
  mask_attr.new_axis_mask = static_cast<int64_t>(static_cast<uint64_t>(mask_attr.new_axis_mask) & spec_mask);
  mask_attr.shrink_axis_mask = static_cast<int64_t>(static_cast<uint64_t>(mask_attr.shrink_axis_mask) & spec_mask);
  mask_attr.new_axis_mask = static_cast<int64_t>(
      (static_cast<uint64_t>(mask_attr.new_axis_mask) & static_cast<uint64_t>(mask_attr.ellipsis_mask)) ^
      static_cast<uint64_t>(mask_attr.new_axis_mask));
  mask_attr.shrink_axis_mask = static_cast<int64_t>(
      (static_cast<uint64_t>(mask_attr.shrink_axis_mask) & static_cast<uint64_t>(mask_attr.ellipsis_mask)) ^
      static_cast<uint64_t>(mask_attr.shrink_axis_mask));
  mask_attr.shrink_axis_mask = static_cast<int64_t>(
      (static_cast<uint64_t>(mask_attr.shrink_axis_mask) & static_cast<uint64_t>(mask_attr.new_axis_mask)) ^
      static_cast<uint64_t>(mask_attr.shrink_axis_mask));
  GELOGI("handle mask conflict, new_axis_mask: %lld, shrink_axis_mask: %lld", mask_attr.new_axis_mask,
         mask_attr.shrink_axis_mask);
}

int64_t CountBitNum(const int64_t num) {
  int64_t count = 0L;
  for (auto n = static_cast<size_t>(num); n > 0; n >>= 1) {
    count += static_cast<int64_t>(n & 1UL);
  }
  return count;
}

bool IsInEllipsisMaskRange(const std::pair<int64_t, int64_t> &ellipsis_mask_range, const int64_t pos) {
  return pos >= ellipsis_mask_range.first && pos < ellipsis_mask_range.second;
}

Status AppendNewAxis(const std::pair<int64_t, int64_t> &ellipsis_mask_range, const int64_t new_axis_mask,
                     const std::vector<Expression> &input_dims, std::vector<Expression> &input_append_axis_shape,
                     StrdedSliceIndexInputs &index_input) {
  const size_t begin_len = index_input.start_indexes.size();
  int64_t new_axis_num = 0L;
  for (size_t i = 0U; i < begin_len && i < 64U; ++i) {
    if ((static_cast<uint64_t>(new_axis_mask) & (1ULL << i)) != 0ULL) {
      new_axis_num++;
    }
  }
  uint64_t mask_pos = 0U;
  for (size_t i = 0UL; i < input_dims.size();) {
    const bool is_new_axis_bit =
        mask_pos < begin_len && mask_pos < 64U && (static_cast<uint64_t>(new_axis_mask) & (1ULL << mask_pos)) != 0ULL;
    if (is_new_axis_bit) {
      if (IsInEllipsisMaskRange(ellipsis_mask_range, static_cast<int64_t>(input_append_axis_shape.size()))) {
        input_append_axis_shape.emplace_back(input_dims[i++]);
        index_input.is_new_axis.emplace_back(false);
      } else {
        new_axis_num--;
        input_append_axis_shape.emplace_back(Symbol(1));
        index_input.is_new_axis.emplace_back(true);
        mask_pos++;
      }
    } else {
      input_append_axis_shape.emplace_back(input_dims[i++]);
      index_input.is_new_axis.emplace_back(false);
      mask_pos++;
    }
  }
  while (new_axis_num > 0L) {
    input_append_axis_shape.emplace_back(Symbol(1));
    index_input.is_new_axis.emplace_back(true);
    new_axis_num--;
  }
  return SUCCESS;
}

std::pair<int64_t, int64_t> GetEllipsisMaskRange(const StridedSliceMaskAttr &mask_attr, const int64_t slice_dim_num,
                                                 const int64_t input_size) {
  const int64_t bit_count = CountBitNum(mask_attr.new_axis_mask);
  const int64_t ellipsis_mask_num = input_size + bit_count - slice_dim_num + 1;
  int64_t pos = 0L;
  for (; pos < slice_dim_num; pos++) {
    if (pos < 64L && (static_cast<uint64_t>(mask_attr.ellipsis_mask) & (1ULL << static_cast<uint64_t>(pos))) != 0ULL) {
      break;
    }
  }
  // 左开右闭
  if (pos == slice_dim_num) {
    // 未设置ellipsis_mask
    return std::make_pair(-1, -1);
  }
  GELOGI("ellipsis_mask_range: [%lld, %lld)", pos, pos + ellipsis_mask_num);
  return std::make_pair(pos, pos + ellipsis_mask_num);
}

Status HandleEllipsisMask(const int64_t ellipsis_mask_index, StrdedSliceIndexInputs &index_input) {
  GE_ASSERT_TRUE(index_input.start_indexes.size() == index_input.strides_indexes.size(),
                 "start_index size: %zu should equal strides_index size: %zu", index_input.start_indexes.size(),
                 index_input.strides_indexes.size());
  for (int64_t i = 0; i < static_cast<int64_t>(index_input.start_indexes.size()); i++) {
    if (i == ellipsis_mask_index) {
      index_input.start_indexes[i] = Symbol(0);
      index_input.strides_indexes[i] = Symbol(1);
      break;
    }
  }
  return SUCCESS;
}

Status FillMissionIndex(const std::pair<int64_t, int64_t> &ellipsis_mask_range,
                        const std::vector<Expression> &input_dims, const StridedSliceMaskAttr &strided_slice_attr,
                        StrdedSliceIndexInputs &index_input) {
  std::vector<Expression> origin_start_indexes = index_input.start_indexes;
  std::vector<Expression> origin_strides_indexes = index_input.strides_indexes;
  const size_t ori_start_size = origin_start_indexes.size();
  for (size_t i = ori_start_size; i < input_dims.size(); i++) {
    origin_start_indexes.emplace_back(Symbol(0));
    origin_strides_indexes.emplace_back(Symbol(1));
  }
  origin_start_indexes.resize(input_dims.size());
  origin_strides_indexes.resize(input_dims.size());
  index_input.start_indexes.clear();
  index_input.strides_indexes.clear();
  int64_t start_index_pos = 0L;
  for (size_t i = 0UL; i < input_dims.size(); i++) {
    if (IsInEllipsisMaskRange(ellipsis_mask_range, static_cast<int64_t>(i))) {
      index_input.start_indexes.emplace_back(Symbol(0));
      index_input.strides_indexes.emplace_back(Symbol(1));
      if (static_cast<int64_t>(i) == ellipsis_mask_range.first) {
        start_index_pos++;
      }
      continue;
    }
    const uint64_t mask_bit =
        (start_index_pos >= 0L && start_index_pos < 64L) ? (1ULL << static_cast<uint64_t>(start_index_pos)) : 0ULL;
    const bool has_begin_mask = (static_cast<uint64_t>(strided_slice_attr.begin_mask) & mask_bit) != 0ULL;
    if (has_begin_mask) {
      int64_t strides_value = 0L;
      GE_ASSERT_TRUE(origin_strides_indexes[start_index_pos].GetConstValue(strides_value));
      index_input.start_indexes.emplace_back((strides_value > 0L) ? Symbol(0) : input_dims[i] - Symbol(1));
    } else if (static_cast<size_t>(start_index_pos) >= ori_start_size) {
      index_input.start_indexes.emplace_back(Symbol(0));
    } else {
      index_input.start_indexes.emplace_back(
          NormalizeAndClampStartIndex(origin_start_indexes[start_index_pos], input_dims[i]));
    }
    index_input.strides_indexes.emplace_back(origin_strides_indexes[start_index_pos]);
    start_index_pos++;
  }
  return ge::SUCCESS;
}

Status HandleMaskAttr(const std::pair<int64_t, int64_t> &ellipsis_mask_range,
                      const std::vector<Expression> &input_append_axis_shape,
                      const StridedSliceMaskAttr &strided_slice_attr, StrdedSliceIndexInputs &index_input) {
  // 处理ellipsis_mask
  GE_ASSERT_SUCCESS(HandleEllipsisMask(ellipsis_mask_range.first, index_input));
  // 补充缺省的index维度并优先处理 begin_mask，避免在被覆盖的 begin 上生成无效 guard
  return FillMissionIndex(ellipsis_mask_range, input_append_axis_shape, strided_slice_attr, index_input);
}
}  // namespace

graphStatus InferShapeStridedSlice(const std::vector<Expression> &input_x_dims, const StridedSliceMaskAttr &mask_attr,
                                   StrdedSliceIndexInputs &index_input) {
  auto stride_slice_attr = mask_attr;
  HandleMaskConflict(stride_slice_attr, index_input.start_indexes.size());
  const std::pair<int64_t, int64_t> ellipsis_mask_range =
      GetEllipsisMaskRange(stride_slice_attr, static_cast<int64_t>(index_input.start_indexes.size()),
                           static_cast<int64_t>(input_x_dims.size()));
  std::vector<Expression> input_append_axis_shape;
  GE_ASSERT_SUCCESS(AppendNewAxis(ellipsis_mask_range, stride_slice_attr.new_axis_mask, input_x_dims,
                                  input_append_axis_shape, index_input));
  GE_ASSERT_SUCCESS(HandleMaskAttr(ellipsis_mask_range, input_append_axis_shape, stride_slice_attr, index_input));
  return SUCCESS;
}
}  // namespace ge
