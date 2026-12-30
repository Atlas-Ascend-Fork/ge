/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "lowering_impl.h"
#include <cmath>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include "common/checker.h"
#include "common/ge_inner_attrs.h"
#include "graph_metadef/graph/debug/ge_util.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/debug/ge_op_types.h"
#include "graph/graph.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/tensor_utils.h"
#include "graph/symbolizer/symbolic_utils.h"
#include "fusion/autofuse_attrs.h"
#include "utils/autofuse_utils.h"
#include "utils/auto_fuse_config.h"
#include "lowering/asc_lowerer/asc_overrides.h"
#include "lowering/asc_lowerer/loop_common.h"
#include "lowering/op_helper/stridedslice.h"
#include "common/autofuse_backend_spec_api.h"
#include "can_fuse/backend/backend_utils.h"
#include "lowering/op_helper/cube.h"
#include "common/fp16_t/fp16_t.h"

namespace ge {
using namespace autofuse;
namespace {
constexpr int gather_mode_two = 2;
constexpr int gather_data_num_two = 2;
constexpr int gather_data_num_three = 3;
constexpr int len_of_num_to_str = 20;
const std::vector<std::string> kControlOpTypes = {
    "If",       "Case",         "While",        "Switch",        "RefSwitch",        "Merge",
    "RefMerge", "Enter",        "RefEnter",     "NextIteration", "RefNextIteration", "Exit",
    "RefExit",  "StreamActive", "StreamSwitch", "StreamMerge",   "LoopCond"};

// 检查是否因为尾轴太小而跳过lowering
// 返回true表示应该跳过，false表示继续lowering
static bool ShouldSkipLoweringForSmallLastAxis(const NodePtr &node, const std::vector<Expression> &src_dims,
                                               const std::vector<size_t> &reduce_axes_u,
                                               const InDataAnchorPtr &reduce_anchor) {
  // 输入tensor的dim>1
  if (src_dims.size() <= 1) {
    return false;
  }

  const size_t last_axis_idx = src_dims.size() - 1;
  const size_t second_last_axis_idx = src_dims.size() - 2;

  // 检查尾轴和倒数第二个轴是否不同（即是否在reduce_axes中只有一个）
  bool last_axis_in_reduce =
      std::find(reduce_axes_u.begin(), reduce_axes_u.end(), last_axis_idx) != reduce_axes_u.end();
  bool second_last_axis_in_reduce =
      std::find(reduce_axes_u.begin(), reduce_axes_u.end(), second_last_axis_idx) != reduce_axes_u.end();
  // 当尾轴和倒数第二个轴不同时
  if (last_axis_in_reduce != second_last_axis_in_reduce) {
    // 获取尾轴的大小
    const auto &last_axis_expr = src_dims[last_axis_idx];
    // 判断是否为常量表达式
    if (!last_axis_expr.IsConstExpr()) {
      // 如果不是常量，无法判断，不跳过
      return false;
    }

    // 获取输入数据类型大小
    ge::DataType input_dtype = ge::DT_FLOAT;
    const auto input_op_desc = reduce_anchor->GetPeerOutAnchor()->GetOwnerNode()->GetOpDesc();
    if (input_op_desc != nullptr && input_op_desc->GetOutputDescPtr(0) != nullptr) {
      input_dtype = input_op_desc->GetOutputDescPtr(0)->GetDataType();
    }
    size_t dtype_size = ge::GetSizeByDataType(input_dtype);

    // 先用IsConstExpr判断是否为常量，再用GetConstValue获取值
    int64_t last_axis_size = 0;
    (void)last_axis_expr.GetConstValue(last_axis_size);

    // 判断尾轴大小乘以dtypesize < 64时，返回true（跳过lowering）
    if (last_axis_size > 0 && (static_cast<size_t>(last_axis_size) * dtype_size < 64ULL)) {
      GELOGI("Skip lowering node %s, as: Last axis size[%ld] * dtype_size[%zu] < 64.", node->GetNamePtr(),
             last_axis_size, dtype_size);
      return true;
    }
  }

  return false;
}

constexpr int transpose_two_perms = 2;
constexpr int transpose_three_perms = 3;
constexpr int transpose_four_perms = 4;
constexpr int transpose_five_perms = 5;

constexpr int fp32_help_min_exponent = -126;
constexpr int fp32_help_rec_one_exponent = 38;
constexpr int fp32_help_rec_sec_exponent = 44;
constexpr int fp16_help_min_exponent = -24;
constexpr int fp16_help_rec_one_exponent = 12;
constexpr int help_min_precision = 50;
constexpr double pow_base_two = 2.0;
constexpr size_t kMaxConcatDynInputNum = 32UL;
constexpr size_t kTileToConcatMaxMultiple = 6UL;
using Permutation = std::vector<int64_t>;
const std::set<Permutation> SUPPORTED_TWO_PERMS = {{1, 0}};
const std::set<Permutation> SUPPORTED_THREE_PERMS = {{0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};
const std::set<Permutation> SUPPORTED_FOUR_PERMS = {
    {0, 1, 3, 2}, {0, 2, 1, 3}, {0, 2, 3, 1}, {0, 3, 1, 2}, {0, 3, 2, 1}, {1, 0, 2, 3}, {1, 2, 0, 3}, {1, 2, 3, 0},
    {2, 0, 1, 3}, {2, 1, 0, 3}, {2, 3, 0, 1}, {2, 3, 1, 0}, {3, 0, 1, 2}, {3, 1, 2, 0}, {3, 2, 0, 1}};

graphStatus CollectConcatInputs(const NodePtr &node, int64_t concat_dim_tensor_index, int64_t concat_dim,
                                std::vector<InDataAnchorPtr> &inputs, size_t &dyn_input_num) {
  int64_t input_index = 0;
  for (const auto &in_anchor : node->GetAllInDataAnchors()) {
    GE_ASSERT_NOTNULL(in_anchor);
    const auto cur_index = input_index++;
    if ((concat_dim_tensor_index != -1L) && (cur_index == concat_dim_tensor_index)) {
      continue;
    }
    std::vector<Expression> input_dims;
    LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(in_anchor, input_dims) == GRAPH_SUCCESS, node,
                                "Failed to get input symbol shape.");
    for (int64_t i = concat_dim; i < static_cast<int64_t>(input_dims.size()); ++i) {
      if (!input_dims[i].IsConstExpr()) {
        GELOGD("%s inputs[%d] is dynamic: %s", node->GetNamePtr(), in_anchor->GetIdx(),
               ge::ToString(input_dims).c_str());
        ++dyn_input_num;
        break;
      }
    }
    inputs.emplace_back(in_anchor);
  }
  return GRAPH_SUCCESS;
}

bool ConcatCanBeConvertedToBrc(const std::vector<InDataAnchorPtr> &inputs, int64_t concat_dim) {
  constexpr size_t kConvertToBrcMinInputNum = 6UL;
  GE_CHK_BOOL_RET_SPECIAL_STATUS(inputs.size() < kConvertToBrcMinInputNum, false,
                                 "num_inputs(%zu) < %zu, do not convert to brc", inputs.size(),
                                 kConvertToBrcMinInputNum);
  std::set<const OutDataAnchor *> distinct_src_anchors;
  for (const auto &input : inputs) {
    distinct_src_anchors.emplace(input->GetPeerOutAnchor().get());
  }
  bool can_convert = false;
  std::vector<Expression> input_dims;
  if ((inputs.size() > 1UL) && (distinct_src_anchors.size() == 1UL)) {
    GE_WARN_ASSERT_GRAPH_SUCCESS(loop::GetBufferShape(inputs.front(), input_dims));
    const auto &concat_dim_expr = input_dims[static_cast<size_t>(concat_dim)];
    can_convert = (SymbolicUtils::StaticCheckEq(concat_dim_expr, Symbol(1)) == TriBool::kTrue);
  }
  GELOGD("distinct_src num = %zu, input_dims = %s, concat_dim = %ld, can_convert = %d", distinct_src_anchors.size(),
         ToString(input_dims).c_str(), concat_dim, static_cast<int32_t>(can_convert));
  return can_convert;
}

graphStatus ConcatToBroadcast(const NodePtr &node) {
  std::vector<loop::Index> indices;
  const auto x_anchor = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(x_anchor);
  auto x = loop::Load(x_anchor);
  std::vector<ge::Expression> x_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetInDataAnchor(0), x_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  std::vector<Expression> output_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), output_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-output symbol shape.");
  indices.emplace_back(output_dims);
  indices.emplace_back(x_dims);
  loop::Index broadcast;
  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcast) == GRAPH_SUCCESS, node, "Failed to apply input broadcast");
  loop::Store(node->GetOutDataAnchor(0), loop::Broadcast(x, x_dims, broadcast));
  GELOGD("concat node: %s lowered to broadcast", node->GetNamePtr());
  (void)AttrUtils::SetBool(node->GetOpDesc(), kAttrAutofuseDisableLifting, true);
  return GRAPH_SUCCESS;
}

graphStatus ParseConcatDim(const NodePtr &node, int64_t &concat_dim, int64_t &concat_dim_tensor_index) {
  if (!AttrUtils::GetInt(node->GetOpDesc(), "concat_dim", concat_dim)) {
    concat_dim_tensor_index = node->GetOpDesc()->GetInputIndexByName("concat_dim");
    LOWERING_WARN_RECORD_REASON(concat_dim_tensor_index >= 0, node, "Concat_dim_tensor_index < 0");
    const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
    ge::Tensor concat_dim_tensor;
    LOWERING_WARN_RECORD_REASON(op.GetInputConstData("concat_dim", concat_dim_tensor) == ge::SUCCESS, node,
                                "Failed to get concat dim");

    const std::vector<int64_t> dims = concat_dim_tensor.GetTensorDesc().GetShape().GetDims();
    LOWERING_WARN_RECORD_REASON(dims.empty() || (dims.size() == 1U && dims[0] == 1U), node,
                                "Concat dim must be a scalar or [1]");
    const auto data = concat_dim_tensor.GetData();
    GE_CHK_BOOL_RET_SPECIAL_STATUS(data == nullptr, GRAPH_FAILED, "Concat_dim_tensor is null");

    const ge::DataType tensor_dtype = concat_dim_tensor.GetTensorDesc().GetDataType();
    if (tensor_dtype == ge::DT_INT32) {
      concat_dim = *reinterpret_cast<const int32_t *>(data);
    } else {
      LOWERING_WARN_RECORD_REASON(tensor_dtype == ge::DT_INT64, node, "Concat dim tensor type must be int32 or int64");
      concat_dim = *reinterpret_cast<const int64_t *>(data);
    }
  }
  return GRAPH_SUCCESS;
}

graphStatus LowerConcat(const NodePtr &node) {
  constexpr size_t kMaxFreeSymbols = 16;
  constexpr int32_t kAlgTranspose = 0;
  int64_t concat_dim = 0;
  int64_t concat_dim_tensor_index = -1L;
  GE_WARN_ASSERT(ParseConcatDim(node, concat_dim, concat_dim_tensor_index) == GRAPH_SUCCESS);
  std::vector<Expression> output_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), output_dims) == GRAPH_SUCCESS, node,
                              "Failed to get output symbol");
  concat_dim = concat_dim < 0 ? concat_dim + static_cast<int64_t>(output_dims.size()) : concat_dim;
  LOWERING_WARN_RECORD_REASON(concat_dim >= 0 && concat_dim < static_cast<int64_t>(output_dims.size()), node,
                              "Concat dim %ld must be in dim range [0, %zu)", concat_dim, output_dims.size());
  LOWERING_WARN_RECORD_REASON(output_dims[concat_dim].FreeSymbols().size() <= kMaxFreeSymbols, node,
                              "Output concat dim has too many free symbols: %zu, exceeds max value: %zu",
                              output_dims[concat_dim].FreeSymbols().size(), kMaxFreeSymbols);

  std::vector<InDataAnchorPtr> inputs;
  size_t dyn_input_num = 0;
  // CollectConcatInputs 内部已经调用宏，打印原因
  GE_WARN_ASSERT_GRAPH_SUCCESS(CollectConcatInputs(node, concat_dim_tensor_index, concat_dim, inputs, dyn_input_num));
  if (inputs.size() == 1UL) {
    (void)loop::Store(node->GetOutDataAnchor(0), loop::Load(inputs[0]));
    return GRAPH_SUCCESS;
  }
  const auto backend_spec = ge::GetAutofuseBackendSpec();
  LOWERING_WARN_RECORD_REASON(backend_spec != nullptr, node, "backend spec is nullptr.");
  if ((backend_spec->concat_alg != kAlgTranspose) && ConcatCanBeConvertedToBrc(inputs, concat_dim)) {
    // ConcatToBroadcast 内部已经调用宏，存储原因
    GE_WARN_ASSERT_GRAPH_SUCCESS(ConcatToBroadcast(node));
    return GRAPH_SUCCESS;
  }
  // 每个动态shape的输入会单独分组，太多会导致编译时间过长，函数栈过大等问题，性能大概率也不好
  LOWERING_WARN_RECORD_REASON(
      (dyn_input_num <= kMaxConcatDynInputNum) || (inputs.size() > backend_spec->concat_max_input_num), node,
      "too many dynamic inputs: %zu, exceeds max value: %zu", dyn_input_num, kMaxConcatDynInputNum);
  loop::StoreConcat(node->GetOutDataAnchor(0), inputs, static_cast<size_t>(concat_dim));
  return GRAPH_SUCCESS;
}

graphStatus GetMultiples(const NodePtr &node, std::vector<int64_t> &multiples) {
  if (AttrUtils::GetListInt(node->GetOpDesc(), "multiples", multiples)) {
    return GRAPH_SUCCESS;
  }
  const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
  ge::Tensor multiples_tensor;
  LOWERING_WARN_RECORD_REASON(op.GetInputConstData("multiples", multiples_tensor) == ge::SUCCESS, node,
                              "Failed to get multiples dim");

  const std::vector<int64_t> dims = multiples_tensor.GetTensorDesc().GetShape().GetDims();
  LOWERING_WARN_RECORD_REASON(dims.size() == 1U, node, "The number of multiples dims (%zu) is not 1.", dims.size());
  LOWERING_WARN_RECORD_REASON(multiples_tensor.GetData() != nullptr, node, "Multiples_tensor is null");

  const ge::DataType tensor_dtype = multiples_tensor.GetTensorDesc().GetDataType();
  for (int64_t i = 0L; i < dims[0]; ++i) {
    if (tensor_dtype == ge::DT_INT32) {
      auto casted_axis = reinterpret_cast<const int32_t *>(multiples_tensor.GetData() + i * sizeof(int32_t));
      GE_ASSERT_NOTNULL(casted_axis);
      int32_t axis = *casted_axis;
      multiples.emplace_back(axis);
    } else if (tensor_dtype == ge::DT_INT64) {
      auto casted_axis = reinterpret_cast<const int64_t *>(multiples_tensor.GetData() + i * sizeof(int64_t));
      GE_ASSERT_NOTNULL(casted_axis);
      int64_t axis = *casted_axis;
      multiples.emplace_back(axis);
    } else {
      LOWERING_WARN_RECORD_REASON(false, node, "Multiples must be int32 or int64");
    }
  }
  return GRAPH_SUCCESS;
}

bool CanLoweringToBrc(const loop::Index &in_dims, const std::vector<int64_t> &multiples, size_t new_axis_count,
                      std::vector<loop::BroadcastOp::DimKind> &brc_status, std::deque<size_t> &concat_dims) {
  bool can_lowering_to_brc = true;
  for (auto i = 0U; i < in_dims.size(); i++) {
    auto m_index = i + new_axis_count;
    GE_WARN_ASSERT(m_index < multiples.size(), "multiples index (%zu) out of range (size=%zu)", m_index,
                   multiples.size());
    if (multiples[m_index] != 1) {
      concat_dims.emplace_front(i);
      can_lowering_to_brc =
          can_lowering_to_brc && (SymbolicUtils::StaticCheckEq(in_dims[i], Symbol(1)) == TriBool::kTrue);
    }
    if (can_lowering_to_brc) {
      brc_status.emplace_back(multiples[m_index] == 1L ? loop::BroadcastOp::DimKind::NORMAL
                                                       : loop::BroadcastOp::DimKind::BROADCAST);
    }
  }
  return can_lowering_to_brc;
}

/**
 *  Tile/TileD算子Lowering函数
 *  1. 获取复制次数 -> multiples
 *  2. 获取输入Shape，若长度 ＜ multiples长度，则从0位置开始补1 -> in_dims
 *  3. 若in_dims长度小，则标记为补轴
 *  4.1 支持可以等效成Broadcast的场景，判断逻辑如下：
 *    统计每根轴是否需要广播：其余轴判断是否需要广播。支持的场景是：in_dims[i]或multiples[i]至少有1个为1。
 *    将Tile/TileD 算子 Lowering成Broadcast算子
 *  4.2  支持等效单个concat的场景
 */
graphStatus LowerTile(const NodePtr &node) {
  // 1. 获取 multiples
  std::vector<int64_t> multiples;
  LOWERING_WARN_RECORD_REASON(GetMultiples(node, multiples) == GRAPH_SUCCESS, node, "Failed to get multiples param");
  // 2. 获取输入Shape
  loop::Index in_dims;
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto input_src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(input_src);
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input_src, in_dims) == GRAPH_SUCCESS, node,
                              "Failed to get input shape");

  // 3. 如果in_dims长度小，则需要从前往后补轴
  LOWERING_WARN_RECORD_REASON(multiples.size() >= in_dims.size(), node,
                              "Not supported multiples.size=%zu < in_dims.size=%zu", multiples.size(), in_dims.size());
  auto new_axis_count = multiples.size() - in_dims.size();
  std::vector<loop::BroadcastOp::DimKind> brc_status{new_axis_count, loop::BroadcastOp::DimKind::NEW_AXIS};
  std::deque<size_t> concat_dims;
  for (unsigned long i = 0; i < new_axis_count; ++i) {
    concat_dims.emplace_front(i);
  }

  // 获取输出Shape
  auto output_anchor = node->GetOutDataAnchor(0);
  GE_ASSERT_NOTNULL(output_anchor);
  // 4. 判断是否支持等效为广播或concat
  bool can_lowering_to_brc = CanLoweringToBrc(in_dims, multiples, new_axis_count, brc_status, concat_dims);
  // 支持Lowering成broadcast
  if (can_lowering_to_brc) {
    auto brc = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), brc_status);
    (void)loop::Store(output_anchor, brc);
    return GRAPH_SUCCESS;
  }

  // 支持Lowering成单个concat
  LOWERING_WARN_RECORD_REASON(concat_dims.size() == 1U, node, "Not supported more than 1 axis to be tiled");
  auto in_anchor = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(in_anchor);
  auto dim = concat_dims[0];
  LOWERING_WARN_RECORD_REASON(dim + new_axis_count < multiples.size(), node,
                              "multiples index (%zu) out of range (size=%zu)", dim + new_axis_count, multiples.size());
  auto multiple = multiples[dim + new_axis_count];
  auto has_dyn_dim = std::any_of(in_dims.cbegin() + dim, in_dims.cend(),
                                 [](const ge::Expression &dim) -> bool { return (!dim.IsConstExpr()); });
  LOWERING_WARN_RECORD_REASON(((!has_dyn_dim) || (static_cast<size_t>(multiple) <= kTileToConcatMaxMultiple)), node,
                              "Too many dynamic inputs: %ld, exceeds max value: %zu", multiple,
                              kTileToConcatMaxMultiple);
  vector<InDataAnchorPtr> inputs(multiple, in_anchor);
  loop::StoreConcat(output_anchor, inputs, dim);
  return GRAPH_SUCCESS;
}

// 此函数内部已经使用宏,函数调用处无需重复记录
graphStatus BroadCastByInDataAnchors(const NodePtr &node, const vector<InDataAnchorPtr> &indata_anchors,
                                     std::vector<loop::Index> &indices, loop::Index &broadcasted) {
  for (auto &in_anchor : indata_anchors) {
    GE_ASSERT_NOTNULL(in_anchor);
    auto src = in_anchor->GetPeerOutAnchor();
    GE_ASSERT_NOTNULL(src);
    auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
    GE_ASSERT_NOTNULL(desc);
    auto sym_attr = desc->GetAttrsGroup<SymbolicDescAttr>();
    LOWERING_WARN_RECORD_REASON(sym_attr != nullptr, in_anchor->GetOwnerNode(), "No symbolic desc attr for node %s",
                                in_anchor->GetOwnerNode()->GetName().c_str());
    indices.emplace_back(AutofuseUtils::GetSymbolDims(sym_attr->symbolic_tensor.GetOriginSymbolShape()));
  }
  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcasted) == GRAPH_SUCCESS, node,
                              "Failed to apply broadcast input");
  return GRAPH_SUCCESS;
}

loop::LoopVar ScalarBroadcast2Size(const std::string &face, ge::DataType dtype, size_t new_size) {
  auto rst = loop::Scalar(face, dtype);
  std::vector<loop::BroadcastOp::DimKind> status(new_size, loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(new_size, loop::BroadcastOp::DimKind::NEW_AXIS);
  rst = loop::Broadcast(rst, status);
  return rst;
}

using TensorValue = std::variant<float, int8_t, int32_t, uint8_t, int16_t, uint16_t, uint32_t>;
template <typename Func>
string ProcessScalarTensor(const vector<ge::Tensor> &tensors, Func &&func) {
  GE_ASSERT(!tensors.empty());
  vector<TensorValue> scalar_tensors;
  const ge::DataType dtype = tensors[0].GetDataType();
  for (auto &tensor : tensors) {
    GE_ASSERT(tensor.GetDataType() == dtype);
    const void *data = tensor.GetData();
    switch (dtype) {
      case ge::DT_FLOAT16: {
        const auto raw = *reinterpret_cast<const uint16_t *>(data);
        scalar_tensors.emplace_back(ge::fp16_t(raw).ToFloat());
        break;
      }
      case ge::DT_FLOAT:
        scalar_tensors.emplace_back(*reinterpret_cast<const float *>(data));
        break;
      case ge::DT_INT8:
        scalar_tensors.emplace_back(*reinterpret_cast<const int8_t *>(data));
        break;
      case ge::DT_INT32:
        scalar_tensors.emplace_back(*reinterpret_cast<const int32_t *>(data));
        break;
      case ge::DT_UINT8:
        scalar_tensors.emplace_back(*reinterpret_cast<const uint8_t *>(data));
        break;
      case ge::DT_INT16:
        scalar_tensors.emplace_back(*reinterpret_cast<const int16_t *>(data));
        break;
      case ge::DT_UINT16:
        scalar_tensors.emplace_back(*reinterpret_cast<const uint16_t *>(data));
        break;
      case ge::DT_UINT32:
        scalar_tensors.emplace_back(*reinterpret_cast<const uint32_t *>(data));
        break;
      default:
        return "";
    }
  }
  return func(scalar_tensors);
}

bool IsClose(float a, float b, float rel_tol = 1e-08, float abs_tol = 0.0) {
  return std::abs(a - b) <= std::max(rel_tol * std::max(std::abs(a), std::abs(b)), abs_tol);
}

template <typename T>
std::string ToPrecString(T x, int prec = 3) {
  std::ostringstream oss;
  oss.precision(prec);  // 设置小数点后位数
  oss << std::fixed << x;
  return oss.str();
}

//  x <= 0 输出 0; x > 0 输出 1;
loop::LoopVar CalculateOneOrZero(const loop::LoopVar &input, DataType dtype,
                                 const std::vector<loop::BroadcastOp::DimKind> &status) {
  auto help_min = input;
  auto help_rec_one = input;
  auto help_rec_sec = input;
  if (dtype == DT_FLOAT) {
    help_min = loop::Scalar(ToPrecString(std::pow(pow_base_two, fp32_help_min_exponent), help_min_precision), dtype);
    help_rec_one = loop::Scalar(ToPrecString(std::pow(pow_base_two, fp32_help_rec_one_exponent)), dtype);
    help_rec_sec = loop::Scalar(ToPrecString(std::pow(pow_base_two, fp32_help_rec_sec_exponent)), dtype);
  } else if (dtype == DT_FLOAT16) {
    help_min = loop::Scalar(ToPrecString(std::pow(pow_base_two, fp16_help_min_exponent), help_min_precision), dtype);
    help_rec_one = loop::Scalar(ToPrecString(std::pow(pow_base_two, fp16_help_rec_one_exponent)), dtype);
    help_rec_sec = help_rec_one;
  } else if (dtype == DT_INT32) {
    help_min = loop::Scalar("1", dtype);
    help_rec_one = help_min;
    help_rec_sec = help_min;
  } else {
    GE_WARN_ASSERT(false, "Dtype is not supported to calculate");
  }
  help_min = loop::Broadcast(help_min, status);
  help_rec_one = loop::Broadcast(help_rec_one, status);
  help_rec_sec = loop::Broadcast(help_rec_sec, status);
  auto zero = loop::Broadcast(loop::Scalar("0", dtype), status);
  auto safe_input = input;
  if ((dtype == DT_FLOAT) || (dtype == DT_FLOAT16)) {
    safe_input = loop::Where(loop::IsNan(input), zero, input);
  }
  auto min_y = loop::Minimum(safe_input, help_min);
  auto max_y = loop::Maximum(min_y, zero);
  auto result = loop::Mul(max_y, help_rec_one);
  if (dtype == DT_FLOAT) {
    result = loop::Mul(result, help_rec_sec);
  }
  result = loop::Mul(result, help_rec_sec);
  return result;
}

graphStatus ParseSplitNodeAndValidate(const NodePtr &split_node, InDataAnchorPtr &in_data_anchor, int64_t &split_dim,
                                      vector<ge::Expression> &x_dims) {
  const auto desc = split_node->GetOpDesc();
  GE_ASSERT_NOTNULL(desc);
  int32_t input_idx = desc->GetInputIndexByName("x");
  GE_ASSERT_TRUE(input_idx != -1);
  in_data_anchor = split_node->GetInDataAnchor(input_idx);
  GE_ASSERT_NOTNULL(in_data_anchor);
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(in_data_anchor, x_dims) == GRAPH_SUCCESS, split_node,
                              "Failed to get input x symbol");
  GE_ASSERT_TRUE(!x_dims.empty());
  vector<int64_t> split_dim_list = {};
  LOWERING_WARN_RECORD_REASON(
      AutofuseUtils::GetListIntByInputOrAttr(split_node, split_dim_list, "split_dim", "split_dim") == GRAPH_SUCCESS,
      split_node, "Failed to get split_dim by input or attr");
  GE_ASSERT_TRUE(!split_dim_list.empty());
  split_dim = split_dim_list[0];
  GE_ASSERT_TRUE(
      (split_dim < static_cast<int64_t>(x_dims.size())) && (split_dim >= -static_cast<int64_t>(x_dims.size())),
      "Split dim %ld must be in rank range [-%zu, %zu).", split_dim, x_dims.size(), x_dims.size());
  if (split_dim < 0) {
    split_dim += static_cast<int64_t>(x_dims.size());
  }
  GE_ASSERT_NOTNULL(in_data_anchor);
  GE_ASSERT_TRUE((split_dim >= 0L) && (!x_dims.empty()) && (x_dims.size() > static_cast<size_t>(split_dim)));
  return GRAPH_SUCCESS;
}

graphStatus ComputeSplitSplits(const NodePtr &node, const Expression &x_dim, vector<Expression> &size_splits) {
  vector<int64_t> num_split_list = {};
  LOWERING_WARN_RECORD_REASON(
      AutofuseUtils::GetListIntByInputOrAttr(node, num_split_list, "num_split", "num_split") == GRAPH_SUCCESS, node,
      "Failed to get num_split.");
  LOWERING_WARN_RECORD_REASON(!num_split_list.empty(), node, "num_split_list is empty");

  vector<int64_t> size_splits_list = {};
  if (node->GetType() == AF_SPLITVD || node->GetType() == AF_SPLITV) {
    LOWERING_WARN_RECORD_REASON(
        AutofuseUtils::GetListIntByInputOrAttr(node, size_splits_list, "size_splits", "size_splits") == GRAPH_SUCCESS,
        node, "Failed to get size_splits .");
    LOWERING_WARN_RECORD_REASON(!size_splits_list.empty(), node, "size_splits_list is empty");
    for (size_t i = 0U; i < size_splits_list.size(); ++i) {
      size_splits.push_back(Symbol(size_splits_list[i]));
    }
  } else {
    GE_ASSERT_TRUE(num_split_list[0] > 0L);
    size_splits.assign(num_split_list[0], x_dim / Symbol(num_split_list[0]));
  }
  return GRAPH_SUCCESS;
}

bool CheckEndDimHasOne(const NodePtr &node) {
  for (const auto &out_anchor : node->GetAllOutDataAnchors()) {
    std::vector<Expression> output_dims;
    GE_ASSERT_GRAPH_SUCCESS(loop::GetBufferShape(out_anchor, output_dims));
    if (!output_dims.empty()) {
      auto index = output_dims.size() - 1;
      if (SymbolicUtils::StaticCheckEq(output_dims[index], Symbol(1)) == TriBool::kTrue) {
        GELOGI("output end dim has 1, not lowering.");
        return true;
      }
    }
  }
  return false;
}

graphStatus LowerSplitToStridedSlices(const NodePtr &node, const vector<Expression> &x_dims, int64_t &split_dim,
                                      const InDataAnchorPtr &x_anchor) {
  GELOGI("Start lowering split node %s as StridedSlices", node->GetName().c_str());
  vector<Expression> start;
  vector<Expression> stride;
  vector<Expression> size_splits;
  for (size_t i = 0; i < x_dims.size(); ++i) {
    stride.push_back(Symbol(1));
    start.push_back(Symbol(0));
  }
  if (split_dim < 0) {
    split_dim += static_cast<int64_t>(x_dims.size());
  }
  GE_ASSERT_TRUE(split_dim >= 0L);
  // ComputeSplitSplits 内部已经调用宏
  GE_WARN_ASSERT_GRAPH_SUCCESS(ComputeSplitSplits(node, x_dims[split_dim], size_splits));

  LOWERING_WARN_RECORD_REASON(CheckEndDimHasOne(node) != true, node, "End dim has value one");
  Expression offset = Symbol(0);
  int32_t index = 0;
  string not_lowering_reason;
  for (const auto &out_anchor : node->GetAllOutDataAnchors()) {
    start[split_dim] = offset;
    auto split_lowering = loop::StoreStridedSlice(out_anchor, x_anchor, start, stride, x_dims, not_lowering_reason);
    if (!not_lowering_reason.empty()) {
      GraphFusionReasonStore::CountNodeFuseFailReason(node->GetName(), not_lowering_reason,
                                                      GraphFusionReasonStore::FailReasonCategory::NODE_INFO_ERROR);
      loop::StoreExtern(out_anchor);
      continue;
    }
    loop::Store(out_anchor, split_lowering);
    offset = offset + size_splits[index++];
  }
  return GRAPH_SUCCESS;
}

bool InputIsConditionNode(const NodePtr &node) {
  bool node_peerin_node_is_branch = false;
  for (auto in_node : node->GetInNodesPtr()) {
    GE_ASSERT_NOTNULL(in_node);
    if (find(kControlOpTypes.begin(), kControlOpTypes.end(), in_node->GetType()) != kControlOpTypes.end()) {
      node_peerin_node_is_branch = true;
      GELOGI("peer input nodes are branch type: %s", node->GetName().c_str());
      break;
    }
  }
  return node_peerin_node_is_branch;
}

graphStatus LowerSplitToNormalSplit(const NodePtr &node, std::vector<ge::Expression> &x_dims, int64_t split_dim,
                                    const InDataAnchorPtr &x_anchor) {
  GELOGI("Start lowering split node %s as normal split.", node->GetNamePtr());
  LOWERING_WARN_RECORD_REASON(!InputIsConditionNode(node), node, "Input is condition node.");
  LOWERING_WARN_RECORD_REASON((node->GetAllOutDataAnchorsSize() < loop::StoreSplitOp::kSplitCanFuseMaxOutput), node,
                              "Split output count %u must be less than %zu", node->GetAllOutDataAnchorsSize(),
                              loop::StoreSplitOp::kSplitCanFuseMaxOutput);
  if ((x_dims.size() != 1U) && (static_cast<uint32_t>(split_dim) == (x_dims.size() - 1)) &&
      (CheckEndDimHasOne(node) == true) &&
      (node->GetAllOutDataAnchorsSize() > loop::StoreSplitOp::kSplitCanLowerEndDimMaxOutput)) {
    LOWERING_WARN_RECORD_REASON(false, node,
                                "Split node meet (1) x_dims size is not 1, (2) end dim has one, "
                                "(3) node outdata anchors size %u exceed kSplitCanLowerEndDimMaxOutput %zu",
                                node->GetAllOutDataAnchorsSize(), loop::StoreSplitOp::kSplitCanLowerEndDimMaxOutput);
  }

  vector<OutDataAnchorPtr> outputs;
  for (const auto &out_anchor : node->GetAllOutDataAnchors()) {
    outputs.emplace_back(out_anchor);
  }
  string not_lowering_reason;
  auto split = loop::StoreSplit(outputs, x_anchor, static_cast<size_t>(split_dim), not_lowering_reason);
  LOWERING_WARN_RECORD_REASON(not_lowering_reason.empty(), node, not_lowering_reason.c_str());
  return GRAPH_SUCCESS;
}
}  // namespace

graphStatus Broadcast(const std::vector<loop::Index> &indices, loop::Index &broadcasted) {
  GE_ASSERT(!indices.empty());
  size_t max_rank = indices[0].size();
  for (size_t i = 1U; i < indices.size(); ++i) {
    max_rank = std::max(max_rank, indices[i].size());
  }
  broadcasted.clear();
  broadcasted.resize(max_rank, Symbol(1));
  for (size_t current_dim = max_rank; current_dim > 0U; --current_dim) {
    size_t idx = current_dim - 1U;
    for (const auto &index : indices) {
      if (idx + index.size() < max_rank) {
        continue;
      }
      size_t current = idx - (max_rank - index.size());
      if (index.size() <= current || index[current] == broadcasted[idx]) {
        continue;
      }
      broadcasted[idx] = index[current];
      break;
    }
  }
  return GRAPH_SUCCESS;
}

static bool IsBroadcastDimByLoopRoute(const Expression &input_dim, const Expression &output_dim) {
  if (SymbolicUtils::StaticCheckEq(input_dim, output_dim) == TriBool::kTrue) {
    return false;
  }
  if (SymbolicUtils::StaticCheckEq(input_dim, Symbol(1)) == TriBool::kTrue) {
    return true;
  }
  int64_t input_hint = 0;
  int64_t output_hint = 0;
  if (!input_dim.GetHint(input_hint) || !output_dim.GetHint(output_hint) || input_hint == output_hint) {
    return false;
  }
  return input_hint == 1;
}

static bool HasUnsupportedComplementaryBroadcast(const NodePtr &node, const std::vector<loop::Index> &indices,
                                                 const std::vector<ge::DataType> &dtypes,
                                                 const loop::Index &broadcasted) {
  if (indices.size() != 2U ||
      !(((node->GetType() == "LogicalAnd" || node->GetType() == "LogicalOr") &&
         (dtypes[0] == DT_BOOL || dtypes[0] == DT_UINT8) && (dtypes[1] == DT_BOOL || dtypes[1] == DT_UINT8)) ||
        (node->GetType() == "Equal" && dtypes[0] == DT_INT32 && dtypes[1] == DT_INT32))) {
    return false;
  }
  std::string npu_arch;
  if (ge::GetAutofusePlatform(npu_arch) != GRAPH_SUCCESS || npu_arch != "2201") {
    return false;
  }
  size_t broadcast_axes[2] = {0U, 0U};
  size_t effective_axis = 0U;
  for (size_t axis = 0U; axis < broadcasted.size(); ++axis) {
    if (SymbolicUtils::StaticCheckEq(broadcasted[axis], Symbol(1)) == TriBool::kTrue) {
      continue;
    }
    if (effective_axis >= 2U) {
      ++effective_axis;
      break;
    }
    for (size_t input = 0U; input < indices.size(); ++input) {
      const auto &input_dims = indices[input];
      const size_t offset = broadcasted.size() - input_dims.size();
      const Expression input_dim = axis < offset ? Symbol(1) : input_dims[axis - offset];
      if (IsBroadcastDimByLoopRoute(input_dim, broadcasted[axis])) {
        broadcast_axes[input] |= (1U << effective_axis);
      }
    }
    ++effective_axis;
  }
  return effective_axis == 2U && ((broadcast_axes[0U] == 1U && broadcast_axes[1U] == 2U) ||
                                  (broadcast_axes[0U] == 2U && broadcast_axes[1U] == 1U));
}

graphStatus LowerPointwise(const NodePtr &node,
                           const std::function<loop::LoopVar(const std::vector<loop::LoopVar> &)> &kernel) {
  std::vector<loop::Index> indices;
  std::vector<ge::DataType> dtypes;
  for (auto &in_anchor : node->GetAllInDataAnchors()) {
    auto src = in_anchor->GetPeerOutAnchor();
    GE_ASSERT_NOTNULL(src);
    auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
    GE_ASSERT_NOTNULL(desc);
    auto sym_attr = desc->GetAttrsGroup<SymbolicDescAttr>();
    LOWERING_WARN_RECORD_REASON(sym_attr != nullptr, node, "No symbolic desc attr");
    indices.emplace_back(AutofuseUtils::GetSymbolDims(sym_attr->symbolic_tensor.GetOriginSymbolShape()));
    dtypes.emplace_back(desc->GetDataType());
  }

  std::vector<loop::LoopVar> vars;
  if (dtypes.size() > 1U) {
    loop::Index broadcasted;
    LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcasted) == GRAPH_SUCCESS, node, "Input broadcast failed");
    LOWERING_WARN_RECORD_REASON(!HasUnsupportedComplementaryBroadcast(node, indices, dtypes, broadcasted), node,
                                "LogicalAnd/LogicalOr/Equal with complementary 2D broadcast is unsupported");
    for (int32_t i = 0; i < static_cast<int32_t>(dtypes.size()); ++i) {
      vars.emplace_back(loop::Broadcast(loop::Load(node->GetInDataAnchor(i)), indices[i], broadcasted));
    }
  } else if (dtypes.size() == 1U) {
    vars.emplace_back(loop::Load(node->GetInDataAnchor(0)));
  }

  auto out_anchor = node->GetOutDataAnchor(0);
  GE_ASSERT_NOTNULL(out_anchor);

  (void)loop::Store(out_anchor, kernel(vars));
  return GRAPH_SUCCESS;
}

graphStatus GetReduceDims(const NodePtr &node, std::vector<int64_t> &reduce_axes, const std::string &input = "axes",
                          const std::string &attr = "axes") {
  size_t num_inputs = node->GetAllInDataAnchorsSize();
  if (num_inputs == 1U) {
    LOWERING_WARN_RECORD_REASON(AttrUtils::GetListInt(node->GetOpDesc(), attr, reduce_axes), node,
                                "Failed to get listint attr :%s", attr.c_str());
    return GRAPH_SUCCESS;
  }
  GE_ASSERT(num_inputs == 2U);
  const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
  ge::Tensor axes_tensor;
  LOWERING_WARN_RECORD_REASON(op.GetInputConstData(input.c_str(), axes_tensor) == ge::SUCCESS, node,
                              "Failed to get input const data, input is dynamic axes");

  const std::vector<int64_t> dims = axes_tensor.GetTensorDesc().GetShape().GetDims();
  LOWERING_WARN_RECORD_REASON(dims.size() <= 1U, node, "Reduce axis must be a scalar or vector");
  const int64_t num_axes = dims.empty() ? 1 : dims[0];
  LOWERING_WARN_RECORD_REASON(num_axes >= 0, node, "Reduce axis must be positive");
  LOWERING_WARN_RECORD_REASON(axes_tensor.GetData() != nullptr, node, "Input axes tensor is null");

  ge::DataType tensor_dtype = axes_tensor.GetTensorDesc().GetDataType();
  for (int64_t i = 0; i < num_axes; ++i) {
    if (tensor_dtype == ge::DT_INT32) {
      int32_t axis = *reinterpret_cast<const int32_t *>(axes_tensor.GetData() + i * sizeof(int32_t));
      reduce_axes.emplace_back(axis);
    } else if (tensor_dtype == ge::DT_INT64) {
      int64_t axis = *reinterpret_cast<const int64_t *>(axes_tensor.GetData() + i * sizeof(int64_t));
      reduce_axes.emplace_back(axis);
    } else {
      LOWERING_WARN_RECORD_REASON(false, node, "Reduce axis must be int32 or int64");
    }
  }

  return GRAPH_SUCCESS;
}

graphStatus LowerReduction(const NodePtr &node, loop::ReduceType reduce_type) {
  std::vector<int64_t> reduce_axes;
  string input = "axes";
  if (node->GetAllInDataAnchorsSize() == 2U) {
    auto op_desc = node->GetOpDesc();
    GE_ASSERT(op_desc != nullptr);
    input = op_desc->GetInputNameByIndex(1U);
  }
  // 此处不需要调用宏，重复打印跳过lowering日志. GetReduceDims 内部跳过原因较多
  GE_WARN_ASSERT(GetReduceDims(node, reduce_axes, input) == GRAPH_SUCCESS);
  const auto reduce_anchor = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(reduce_anchor);
  std::vector<Expression> src_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(reduce_anchor, src_dims) == GRAPH_SUCCESS, node,
                              "Input %s has no sym shape", loop::BufferName(reduce_anchor).c_str());
  const auto out_anchor = node->GetOutDataAnchor(0);
  std::vector<Expression> dst_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(out_anchor, dst_dims) == GRAPH_SUCCESS, node,
                              "Output %s has no sym shape", loop::BufferName(out_anchor).c_str());
  vector<size_t> reduce_axes_u;
  for (auto reduce_dim : reduce_axes) {
    if (reduce_dim < 0) {
      LOWERING_WARN_RECORD_REASON(reduce_dim + static_cast<int64_t>(src_dims.size()) >= 0, node,
                                  "Reduce axis %ld over rank %zu", reduce_dim, src_dims.size());
      reduce_dim += static_cast<int64_t>(src_dims.size());
    }
    LOWERING_WARN_RECORD_REASON(reduce_dim >= 0 && static_cast<size_t>(reduce_dim) < src_dims.size(), node,
                                "Reduce axis %ld must >=0 and within rank %zu", reduce_dim, src_dims.size());
    reduce_axes_u.emplace_back(static_cast<size_t>(reduce_dim));
  }

  // 检查是否需要跳过lowering：当输入tensor的dim>1，并且尾轴和倒数第二个轴不同时为A轴或者R轴
  // 判断尾轴大小乘以dtypesize < 64时，返回true（跳过lowering）
  // 调用函数内未调用记录宏，故此处需要
  LOWERING_WARN_RECORD_REASON(!ShouldSkipLoweringForSmallLastAxis(node, src_dims, reduce_axes_u, reduce_anchor), node,
                              "Last axis is too small");

  (void)loop::StoreReduction(reduce_type, out_anchor, loop::Load(reduce_anchor), src_dims, reduce_axes_u);
  return GRAPH_SUCCESS;
}

struct SoftmaxV2Info {
  InDataAnchorPtr input;
  OutDataAnchorPtr output;
  std::vector<int64_t> reduce_axes;
  bool need_fp16_to_fp32_cast = false;
};

bool IsSoftmaxComputeDtype(const DataType dtype) {
  return (dtype == DT_FLOAT16) || (dtype == DT_FLOAT) || (dtype == DT_BF16) || (dtype == DT_DOUBLE);
}

graphStatus NormalizeSoftmaxV2Info(const NodePtr &node, SoftmaxV2Info &info) {
  GE_ASSERT_NOTNULL(node);
  const auto op_desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op_desc);
  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == 1U, node,
                              "SoftmaxV2 must have exactly one data input");
  LOWERING_WARN_RECORD_REASON(node->GetAllOutDataAnchorsSize() == 1U, node,
                              "SoftmaxV2 must have exactly one data output");

  info.input = node->GetInDataAnchor(0);
  info.output = node->GetOutDataAnchor(0);
  LOWERING_WARN_RECORD_REASON((info.input != nullptr) && (info.input->GetPeerOutAnchor() != nullptr), node,
                              "SoftmaxV2 input is not connected");
  const auto input_anchor = info.input->GetPeerOutAnchor();
  const auto input_desc = loop::GetBufferDesc(input_anchor.get());
  const auto output_desc = loop::GetBufferDesc(info.output.get());
  LOWERING_WARN_RECORD_REASON((input_desc != nullptr) && (output_desc != nullptr), node,
                              "SoftmaxV2 input or output TensorDesc is null");

  bool reuse_input = false;
  LOWERING_WARN_RECORD_REASON(TensorUtils::GetReuseInput(*output_desc, reuse_input) == GRAPH_SUCCESS, node,
                              "Failed to get output reuse-input flag");
  LOWERING_WARN_RECORD_REASON(!reuse_input, node, "SoftmaxV2 output reuses an input");

  std::vector<Expression> input_shape;
  std::vector<Expression> output_shape;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(info.input, input_shape) == GRAPH_SUCCESS, node,
                              "SoftmaxV2 input has no symbolic shape");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(info.output, output_shape) == GRAPH_SUCCESS, node,
                              "SoftmaxV2 output has no symbolic shape");
  LOWERING_WARN_RECORD_REASON(!input_shape.empty(), node, "SoftmaxV2 rank must be greater than zero");
  LOWERING_WARN_RECORD_REASON(input_shape.size() == output_shape.size(), node,
                              "SoftmaxV2 input and output ranks differ");
  for (size_t i = 0U; i < input_shape.size(); ++i) {
    LOWERING_WARN_RECORD_REASON(SymbolicUtils::StaticCheckEq(input_shape[i], output_shape[i]) == TriBool::kTrue, node,
                                "SoftmaxV2 input and output shapes differ at dim %zu", i);
  }

  std::vector<int64_t> axes;
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetListInt(op_desc, "axes", axes), node, "SoftmaxV2 has no axes attribute");
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetBool(op_desc, "half_to_float", info.need_fp16_to_fp32_cast), node,
                              "SoftmaxV2 has no half_to_float attribute");

  LOWERING_WARN_RECORD_REASON(!axes.empty(), node, "SoftmaxV2 axes are empty");
  std::set<int64_t> normalized_axes;
  for (auto axis : axes) {
    if (axis < 0) {
      axis += static_cast<int64_t>(input_shape.size());
    }
    LOWERING_WARN_RECORD_REASON((axis >= 0) && (static_cast<size_t>(axis) < input_shape.size()), node,
                                "SoftmaxV2 axis %ld is out of range for rank %zu", axis, input_shape.size());
    LOWERING_WARN_RECORD_REASON(normalized_axes.insert(axis).second, node, "SoftmaxV2 axis %ld is duplicated", axis);
    // A reduction over a singleton axis is the identity. Do not emit a Reduce
    // whose only reduction axis can later be removed by invalid-axis cleanup.
    if (SymbolicUtils::StaticCheckEq(input_shape[static_cast<size_t>(axis)], Symbol(1)) != TriBool::kTrue) {
      info.reduce_axes.emplace_back(axis);
    }
  }

  const auto input_dtype = input_desc->GetDataType();
  const auto output_dtype = output_desc->GetDataType();
  if (info.need_fp16_to_fp32_cast) {
    LOWERING_WARN_RECORD_REASON((input_dtype == DT_FLOAT16) && (output_dtype == DT_FLOAT), node,
                                "SoftmaxV2 half_to_float requires FLOAT16 input and FLOAT output");
  } else {
    LOWERING_WARN_RECORD_REASON(input_dtype == output_dtype, node,
                                "SoftmaxV2 input and output dtypes must be the same");
    LOWERING_WARN_RECORD_REASON(IsSoftmaxComputeDtype(input_dtype), node,
                                "SoftmaxV2 dtype does not match the source OP");
  }
  return GRAPH_SUCCESS;
}

graphStatus LowerSoftmaxV2(const NodePtr &node) {
  SoftmaxV2Info info;
  GE_WARN_ASSERT(NormalizeSoftmaxV2Info(node, info) == GRAPH_SUCCESS);

  auto x = loop::Load(info.input);
  if (info.need_fp16_to_fp32_cast) {
    x = loop::Cast(x, DT_FLOAT);
  }
  auto max = x;
  for (const auto axis : info.reduce_axes) {
    max = loop::ReduceThenBroadcast(loop::ReduceType::MAX, max, axis);
  }
  auto exp = loop::Exp(loop::Sub(x, max));
  auto sum = exp;
  for (const auto axis : info.reduce_axes) {
    sum = loop::ReduceThenBroadcast(loop::ReduceType::SUM, sum, axis);
  }
  (void)loop::Store(info.output, loop::TrueDiv(exp, sum));
  return GRAPH_SUCCESS;
}

graphStatus LowerLogSoftmax(const NodePtr &node) {
  GE_ASSERT_NOTNULL(node);
  const auto desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(desc);
  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == 1U && node->GetAllOutDataAnchorsSize() == 1U, node,
                              "LogSoftmaxV2 requires one input and one output");
  const auto input = node->GetInDataAnchor(0);
  const auto output = node->GetOutDataAnchor(0);
  LOWERING_WARN_RECORD_REASON(input != nullptr && input->GetPeerOutAnchor() != nullptr && output != nullptr, node,
                              "LogSoftmaxV2 input or output is not available");
  const auto input_desc = loop::GetBufferDesc(input->GetPeerOutAnchor().get());
  const auto output_desc = loop::GetBufferDesc(output.get());
  LOWERING_WARN_RECORD_REASON(input_desc != nullptr && output_desc != nullptr, node, "LogSoftmaxV2 TensorDesc is null");
  const auto dtype = input_desc->GetDataType();
  LOWERING_WARN_RECORD_REASON(IsSoftmaxComputeDtype(dtype) && output_desc->GetDataType() == dtype, node,
                              "LogSoftmaxV2 requires matching FLOAT16, BF16, FLOAT or DOUBLE input/output");
  bool reuse_input = false;
  LOWERING_WARN_RECORD_REASON(TensorUtils::GetReuseInput(*output_desc, reuse_input) == GRAPH_SUCCESS && !reuse_input,
                              node, "LogSoftmaxV2 output reuses an input");
  std::vector<Expression> input_shape;
  std::vector<Expression> output_shape;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input, input_shape) == GRAPH_SUCCESS &&
                                  loop::GetBufferShape(output, output_shape) == GRAPH_SUCCESS,
                              node, "LogSoftmaxV2 shape is unavailable");
  LOWERING_WARN_RECORD_REASON(!input_shape.empty() && input_shape.size() == output_shape.size(), node,
                              "LogSoftmaxV2 input/output ranks differ or are zero");
  for (size_t i = 0U; i < input_shape.size(); ++i) {
    LOWERING_WARN_RECORD_REASON(SymbolicUtils::StaticCheckEq(input_shape[i], output_shape[i]) == TriBool::kTrue, node,
                                "LogSoftmaxV2 input/output shapes differ at dim %zu", i);
  }
  std::vector<int64_t> axes;
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetListInt(desc, "axes", axes) && !axes.empty(), node,
                              "LogSoftmaxV2 axes are missing or empty");
  std::set<int64_t> seen_axes;
  std::vector<int64_t> reduce_axes;
  for (auto axis : axes) {
    if (axis < 0) {
      axis += static_cast<int64_t>(input_shape.size());
    }
    LOWERING_WARN_RECORD_REASON(axis >= 0 && static_cast<size_t>(axis) < input_shape.size(), node,
                                "LogSoftmaxV2 axis %ld is out of range", axis);
    LOWERING_WARN_RECORD_REASON(seen_axes.insert(axis).second, node, "LogSoftmaxV2 axis %ld is duplicated", axis);
    if (SymbolicUtils::StaticCheckEq(input_shape[static_cast<size_t>(axis)], Symbol(1)) != TriBool::kTrue) {
      reduce_axes.emplace_back(axis);
    }
  }

  auto x = loop::Load(input);
  const bool promote = dtype == DT_FLOAT16 || dtype == DT_BF16;
  if (promote) {
    x = loop::Cast(x, DT_FLOAT);
  }
  auto max = x;
  for (const auto axis : reduce_axes) {
    max = loop::ReduceThenBroadcast(loop::ReduceType::MAX, max, axis);
  }
  auto shifted = loop::Sub(x, max);
  auto sum = loop::Exp(shifted);
  for (const auto axis : reduce_axes) {
    sum = loop::ReduceThenBroadcast(loop::ReduceType::SUM, sum, axis);
  }
  auto y = loop::Sub(shifted, loop::Ln(sum));
  if (promote) {
    y = loop::Cast(y, dtype);
  }
  (void)loop::Store(output, y);
  return GRAPH_SUCCESS;
}

graphStatus LowerSlice(const NodePtr &node) {
  const auto x_anchor = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(x_anchor);
  std::vector<ge::Expression> x_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(x_anchor, x_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0-th input symbol");
  GE_ASSERT(!x_dims.empty());
  vector<int64_t> offsets = {};
  LOWERING_WARN_RECORD_REASON(
      AutofuseUtils::GetListIntByInputOrAttr(node, offsets, "offsets", "offsets") == GRAPH_SUCCESS, node,
      "Failed to get offsets.");
  LOWERING_WARN_RECORD_REASON(!offsets.empty(), node, "Offset is empty.");
  vector<Expression> start;
  vector<Expression> stride;
  for (const auto &offset : offsets) {
    start.push_back(Symbol(offset));
    stride.push_back(Symbol(1));
  }

  string not_lowering_reason;
  auto slice = loop::StoreStridedSlice(node->GetOutDataAnchor(0), x_anchor, start, stride, x_dims, not_lowering_reason);
  LOWERING_WARN_RECORD_REASON(not_lowering_reason.empty(), node, not_lowering_reason.c_str());
  loop::Store(node->GetOutDataAnchor(0), slice);
  return GRAPH_SUCCESS;
}

graphStatus ConvertToDirectLoad(const NodePtr &node) {
  std::vector<loop::Index> indices;
  const auto x_anchor = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(x_anchor);
  auto x = loop::Load(x_anchor);
  loop::Store(node->GetOutDataAnchor(0), x);
  GELOGI("Stridedslice node: %s lowered to direct load store", node->GetNamePtr());
  (void)AttrUtils::SetBool(node->GetOpDesc(), kAttrAutofuseDisableLifting, true);
  return GRAPH_SUCCESS;
}

bool IsRedundantNode(const NodePtr &node, std::vector<ge::Expression> &x_dims) {
  bool is_redundant_node = true;
  const auto out_anchor = node->GetOutDataAnchor(0);
  std::vector<Expression> dst_dims;
  if (loop::GetBufferShape(out_anchor, dst_dims) != GRAPH_SUCCESS) {
    GELOGI("Skipping direct load conversion for node %s because its output buffer shape is unavailable.",
           node->GetNamePtr());
    return false;
  }
  if (dst_dims.size() != x_dims.size()) {
    return false;
  }
  for (size_t i = 0U; i < dst_dims.size(); ++i) {
    if (SymbolicUtils::StaticCheckEq(x_dims[i], dst_dims[i]) != TriBool::kTrue) {
      is_redundant_node = false;
      break;
    }
  }
  return is_redundant_node;
}

graphStatus LowerStridedSlice(const NodePtr &node) {
  const auto x_anchor = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(x_anchor);
  std::vector<ge::Expression> x_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(x_anchor, x_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape");
  GE_ASSERT(!x_dims.empty());
  bool is_redundant_node = IsRedundantNode(node, x_dims);
  if (is_redundant_node) {
    LOWERING_WARN_RECORD_REASON(ConvertToDirectLoad(node) == GRAPH_SUCCESS, node,
                                "Failed to convert to direct load when this node is redundant.");
    return GRAPH_SUCCESS;
  }
  vector<int64_t> begin_list = {};
  vector<int64_t> stride_list = {};
  LOWERING_WARN_RECORD_REASON(
      AutofuseUtils::GetListIntByInputOrAttr(node, begin_list, "begin", "begin") == GRAPH_SUCCESS, node,
      "Failed to get begin.");
  GE_ASSERT(!begin_list.empty());
  LOWERING_WARN_RECORD_REASON(
      AutofuseUtils::GetListIntByInputOrAttr(node, stride_list, "strides", "strides") == GRAPH_SUCCESS, node,
      "Failed to get strides.");
  GE_ASSERT(!stride_list.empty());
  StridedSliceMaskAttr mask_attr;
  StrdedSliceIndexInputs index_input;
  GE_ASSERT_TRUE(AttrUtils::GetInt(node->GetOpDesc(), "begin_mask", mask_attr.begin_mask));
  GE_ASSERT_TRUE(AttrUtils::GetInt(node->GetOpDesc(), "end_mask", mask_attr.end_mask));
  GE_ASSERT_TRUE(AttrUtils::GetInt(node->GetOpDesc(), "ellipsis_mask", mask_attr.ellipsis_mask));
  GE_ASSERT_TRUE(AttrUtils::GetInt(node->GetOpDesc(), "new_axis_mask", mask_attr.new_axis_mask));
  GE_ASSERT_TRUE(AttrUtils::GetInt(node->GetOpDesc(), "shrink_axis_mask", mask_attr.shrink_axis_mask));

  // begin 可以比 strides 长。未显式指定的维度按步长 1 处理，尾维检查和索引构造使用同一规则。
  const auto stride_at = [&stride_list](size_t i) -> int64_t { return i < stride_list.size() ? stride_list[i] : 1; };
  // ellipsis 和 new_axis 会改变索引与输入轴的对应关系，沿用最后一个显式步长的检查。
  const auto last_stride = (mask_attr.ellipsis_mask == 0 && mask_attr.new_axis_mask == 0)
                               ? stride_at(x_dims.size() - 1U)
                               : stride_list.back();
  LOWERING_WARN_RECORD_REASON(last_stride == 1, node, "The end stride is %ld, it must be equal to one.", last_stride);

  for (size_t i = 0; i < begin_list.size(); ++i) {
    const auto stride = stride_at(i);
    LOWERING_WARN_RECORD_REASON(stride >= 0, node, "The value stride is %ld, it must be greater than or equal to zero.",
                                stride);
    index_input.start_indexes.push_back(Symbol(begin_list[i]));
    index_input.strides_indexes.push_back(Symbol(stride));
  }
  LOWERING_WARN_RECORD_REASON(InferShapeStridedSlice(x_dims, mask_attr, index_input) == GRAPH_SUCCESS, node,
                              "Failed to InferShapeStridedSlice, please see stridedslice.cpp log");
  string not_lowering_reason;
  auto stride_slice = loop::StoreStridedSlice(node->GetOutDataAnchor(0), x_anchor, index_input.start_indexes,
                                              index_input.strides_indexes, x_dims, not_lowering_reason);
  LOWERING_WARN_RECORD_REASON(not_lowering_reason.empty(), node, not_lowering_reason.c_str());
  loop::Store(node->GetOutDataAnchor(0), stride_slice);
  return GRAPH_SUCCESS;
}

graphStatus ParseV3IndexInputs(const NodePtr &node, const std::vector<ge::Expression> &src_dims,
                               StrdedSliceIndexInputs &idx_in) {
  std::vector<int64_t> begin_list, stride_list, axes;
  (void)AutofuseUtils::GetListIntByInputOrAttr(node, begin_list, "begin", "begin");
  (void)AutofuseUtils::GetListIntByInputOrAttr(node, stride_list, "strides", "strides");
  (void)AutofuseUtils::GetListIntByInputOrAttr(node, axes, "axes", "axes");
  auto begin_expr_list = AutofuseUtils::GetSymbolicOrConstFallback(node, 1, begin_list, "begin");
  auto stride_expr_list = AutofuseUtils::GetSymbolicOrConstFallback(node, 4, stride_list, "strides");
  LOWERING_WARN_RECORD_REASON(!begin_expr_list.empty(), node, "Failed to get stridedslicev3 begin.");

  // strides缺省时，按照begin的长度补1
  if (stride_expr_list.empty() && !begin_expr_list.empty()) {
    GELOGI("stridedslicev3 strides are empty, populating with 1s, size: %zu", begin_expr_list.size());
    stride_expr_list.assign(begin_expr_list.size(), ge::Symbol(1));
  }

  // 根据axes扩充begin和strides
  if (!axes.empty()) {
    std::vector<ge::Expression> padded_begin(src_dims.size(), ge::Symbol(0));
    std::vector<ge::Expression> padded_stride(src_dims.size(), ge::Symbol(1));
    const int64_t dim_size = static_cast<int64_t>(src_dims.size());
    for (size_t i = 0; i < axes.size(); ++i) {
      int64_t axis = axes[i];

      if (axis < 0 && axis >= -dim_size) {
        axis += dim_size;  // 负数索引转换为正数索引
      }

      if (axis >= 0 && static_cast<size_t>(axis) < src_dims.size()) {
        if (i < begin_expr_list.size()) {
          padded_begin[axis] = begin_expr_list[i];
        }
        if (i < stride_expr_list.size()) {
          padded_stride[axis] = stride_expr_list[i];
        }
      }
    }
    begin_expr_list = std::move(padded_begin);
    stride_expr_list = std::move(padded_stride);
  }

  if (!stride_list.empty() && !stride_expr_list.empty() && stride_expr_list.back().Str()) {
    LOWERING_WARN_RECORD_REASON(std::string_view(stride_expr_list.back().Str().get()) == "1", node,
                                "End stride must be 1, got %s.", stride_expr_list.back().Str().get());
  }

  for (size_t i = 0; i < begin_expr_list.size(); ++i) {
    if (i < stride_list.size()) {
      LOWERING_WARN_RECORD_REASON(stride_list[i] >= 0, node, "Stride is %ld, it must be >= 0", stride_list[i]);
    }
    idx_in.start_indexes.push_back(begin_expr_list[i]);
    idx_in.strides_indexes.push_back(stride_expr_list[i]);
  }
  return GRAPH_SUCCESS;
}

graphStatus LowerStridedSliceV3(const NodePtr &node) {
  const auto src_anc = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(src_anc);
  std::vector<ge::Expression> src_dims;

  const auto shape_ret = loop::GetBufferShape(src_anc, src_dims);
  LOWERING_WARN_RECORD_REASON(shape_ret == GRAPH_SUCCESS, node, "Failed to get 0th-input symbol shape");
  GE_ASSERT_TRUE(!src_dims.empty());

  if (IsRedundantNode(node, src_dims)) {
    const auto load_ret = ConvertToDirectLoad(node);
    LOWERING_WARN_RECORD_REASON(load_ret == GRAPH_SUCCESS, node,
                                "Failed to convert to direct load when this node is redundant.");
    return GRAPH_SUCCESS;
  }

  StrdedSliceIndexInputs idx_in;
  const auto parse_ret = ParseV3IndexInputs(node, src_dims, idx_in);
  if (parse_ret != GRAPH_SUCCESS) {
    return parse_ret;
  }
  StridedSliceMaskAttr zero_mask{};
  const auto inf_ret = InferShapeStridedSlice(src_dims, zero_mask, idx_in);
  LOWERING_WARN_RECORD_REASON(inf_ret == GRAPH_SUCCESS, node, "Failed to InferShapeStridedSlice");

  string err_msg;
  auto out_anc = node->GetOutDataAnchor(0);
  auto res_slice =
      loop::StoreStridedSlice(out_anc, src_anc, idx_in.start_indexes, idx_in.strides_indexes, src_dims, err_msg);

  LOWERING_WARN_RECORD_REASON(err_msg.empty(), node, err_msg.c_str());
  loop::Store(out_anc, res_slice);
  return GRAPH_SUCCESS;
}

graphStatus LowerSplit(const NodePtr &node) {
  int64_t split_dim = 0L;
  InDataAnchorPtr x_anchor;
  vector<ge::Expression> x_dims;
  LOWERING_WARN_RECORD_REASON(ParseSplitNodeAndValidate(node, x_anchor, split_dim, x_dims) == GRAPH_SUCCESS, node,
                              "Failed to ParseSplitNodeAndValidate");
  const auto backend_spec = ge::GetAutofuseBackendSpec();
  GE_CHECK_NOTNULL(backend_spec);
  if (split_dim < 0) {
    split_dim += static_cast<int64_t>(x_dims.size());
  }

  if (!backend_spec->slice_split_spec.split_lowered_to_split) {
    return LowerSplitToStridedSlices(node, x_dims, split_dim, x_anchor);
  }
  return LowerSplitToNormalSplit(node, x_dims, split_dim, x_anchor);
}

graphStatus LowerGather(const NodePtr &node) {
  const ge::OpDescPtr gather_op_desc = node->GetOpDesc();
  int64_t op_impl_mode = -1L;
  int64_t batch_dims = -1L;
  int64_t input_nums = 0L;
  bool negative_index_support = false;
  ge::AttrUtils::GetInt(gather_op_desc, "_op_impl_mode_enum", op_impl_mode);
  ge::AttrUtils::GetInt(gather_op_desc, "batch_dims", batch_dims);
  ge::AttrUtils::GetBool(gather_op_desc, "negative_index_support", negative_index_support);
  LOWERING_WARN_RECORD_REASON(
      negative_index_support == false || op_impl_mode != gather_mode_two, node,
      "Gather with negative_index_support must be in high_precision mode, not high_performance mode");
  LOWERING_WARN_RECORD_REASON(op_impl_mode != gather_mode_two, node, "Gather is in high_performance mode");
  LOWERING_WARN_RECORD_REASON(batch_dims == 0, node, "Batch dims must be 0, got %ld", batch_dims);
  std::vector<Expression> dims;
  for (auto &anchor : node->GetAllInDataAnchors()) {
    if (anchor == nullptr || anchor->GetPeerOutAnchor() == nullptr) {
      continue;
    }
    input_nums++;
    loop::GetKernelBox(anchor->GetPeerOutAnchor()).Realize();
  }

  if (input_nums == gather_data_num_two) {  // lowering for Gather
    auto loop_var = loop::GatherLoad(node->GetOutDataAnchor(0), node->GetInDataAnchor(0), node->GetInDataAnchor(1), 0,
                                     negative_index_support);
    (void)loop::Store(node->GetOutDataAnchor(0), loop_var).Realize();
  } else if (input_nums == gather_data_num_three) {  // lowering for GatherV2
    auto in_axis_anchor = node->GetInDataAnchor(2);
    LOWERING_WARN_RECORD_REASON(in_axis_anchor != nullptr, node, "Axis input anchor is nullptr");
    auto node_axis = in_axis_anchor->GetPeerOutAnchor();
    LOWERING_WARN_RECORD_REASON((node_axis != nullptr) && (node_axis->GetOwnerNode() != nullptr) &&
                                    (node_axis->GetOwnerNode()->GetOpDesc() != nullptr),
                                node, "Axis peer node is nullptr");
    auto node_type = node_axis->GetOwnerNode()->GetOpDesc()->GetType();
    LOWERING_WARN_RECORD_REASON(OpTypeUtils::IsConstNode(node_type), node, "Axis is not a CONSTANT input");

    vector<int64_t> axis = {};
    LOWERING_WARN_RECORD_REASON(AutofuseUtils::GetListIntByInputOrAttr(node, axis, "axis", "axis") == GRAPH_SUCCESS,
                                node, "Get axis failed");
    LOWERING_WARN_RECORD_REASON(!axis.empty(), node, "Axis is empty.");

    std::vector<Expression> params_dims;
    LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetInDataAnchor(0), params_dims) == GRAPH_SUCCESS, node,
                                "Failed to get 0-th input symbol");
    axis[0] = axis[0] < 0 ? axis[0] + static_cast<int64_t>(params_dims.size()) : axis[0];
    LOWERING_WARN_RECORD_REASON(axis[0] >= 0 && axis[0] < static_cast<int64_t>(params_dims.size()), node,
                                "Axis %ld must be in dim range [0, %zu)", axis[0], params_dims.size());
    const auto backend_spec = ge::GetAutofuseBackendSpec();
    GE_CHECK_NOTNULL(backend_spec);
    LOWERING_WARN_RECORD_REASON(
        backend_spec->gather_spec.enable_non_tail_gather || axis[0] + 1 == static_cast<int64_t>(params_dims.size()),
        node, "Is not last dim gather");
    auto loop_var = loop::GatherLoad(node->GetOutDataAnchor(0), node->GetInDataAnchor(0), node->GetInDataAnchor(1),
                                     axis[0], negative_index_support);
    (void)loop::Store(node->GetOutDataAnchor(0), loop_var).Realize();
  }
  return GRAPH_SUCCESS;
}

bool IsPermSupported(const Permutation &perm, uint32_t transpose_mode) {
  if (transpose_mode == static_cast<uint32_t>(ge::AutofuseTransposeMode::TRANSPOSE_MODE_UNNORMAL)) {  // 1:非normal模式
    // 先直接判断是否小于等于5维，后续添加合轴后的维度判断
    return perm.size() <= transpose_five_perms;
  }
  switch (perm.size()) {
    case transpose_two_perms:
      return SUPPORTED_TWO_PERMS.find(perm) != SUPPORTED_TWO_PERMS.end();
    case transpose_three_perms:
      return SUPPORTED_THREE_PERMS.find(perm) != SUPPORTED_THREE_PERMS.end();
    case transpose_four_perms:
      return SUPPORTED_FOUR_PERMS.find(perm) != SUPPORTED_FOUR_PERMS.end();
    default:
      return false;
  }
}

graphStatus GetTransposePerms(const NodePtr &node, std::vector<int64_t> &perm) {
  if (!AttrUtils::GetListInt(node->GetOpDesc(), "perm", perm)) {
    const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
    ge::Tensor perm_tensor;
    LOWERING_WARN_RECORD_REASON(op.GetInputConstData("perm", perm_tensor) == ge::SUCCESS, node,
                                "Failed to get perm dim");

    const std::vector<int64_t> dims = perm_tensor.GetTensorDesc().GetShape().GetDims();
    LOWERING_WARN_RECORD_REASON(dims.size() == 1U, node, "Perm dims(%zu) is not 1.", dims.size());
    LOWERING_WARN_RECORD_REASON(perm_tensor.GetData() != nullptr, node, "Perm dims value is null.");

    const ge::DataType tensor_dtype = perm_tensor.GetTensorDesc().GetDataType();
    for (int64_t i = 0L; i < dims[0]; ++i) {
      if (tensor_dtype == ge::DT_INT32) {
        int32_t axis = *reinterpret_cast<const int32_t *>(perm_tensor.GetData() + i * sizeof(int32_t));
        perm.emplace_back(axis);
      } else if (tensor_dtype == ge::DT_INT64) {
        int64_t axis = *reinterpret_cast<const int64_t *>(perm_tensor.GetData() + i * sizeof(int64_t));
        perm.emplace_back(axis);
      } else {
        LOWERING_WARN_RECORD_REASON(false, node, "Multiples must be int32 or int64");
      }
    }
  }
  return GRAPH_SUCCESS;
}

graphStatus LowerTranspose(const NodePtr &node) {
  if (!ge::AutoFuseConfig::LoweringConfig().experimental_lowering_transpose &&
      AutofuseUtils::IsLoweringPassForceDisabledByPlatform()) {
    return PARAM_INVALID;
  }
  // 暂时添加环境变量控制是否启用
  LOWERING_WARN_RECORD_REASON(
      ge::AutoFuseConfig::LoweringConfig().experimental_lowering_transpose, node,
      "Transpose pass is not on, you can enable it by setting AUTOFUSE_FLAGS=\"--autofuse_enable_pass=transpose\""
      " and unsetting AUTOFUSE_FLAGS=\"--autofuse_disable_pass=transpose\"");

  const auto x_anchor = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(x_anchor);
  auto src = x_anchor->GetPeerOutAnchor();
  if (src != nullptr) {
    loop::GetKernelBox(src).Realize();
  }
  std::vector<ge::Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  const ge::DataType input_dtype = desc->GetDataType();
  LOWERING_WARN_RECORD_REASON(((input_dtype == DT_FLOAT16) || (input_dtype == DT_FLOAT)), node,
                              "Input dtype is not float32 or float16, skip lowering");

  auto x = loop::Load(node->GetInDataAnchor(0));
  std::vector<int64_t> perm;
  // 内部打印原因，此处不需要打印
  auto ret = GetTransposePerms(node, perm);
  if (ret != GRAPH_SUCCESS) {
    return ret;
  }

  const auto backend_spec = ge::GetAutofuseBackendSpec();
  GE_CHECK_NOTNULL(backend_spec);
  uint32_t transpose_mode = backend_spec->transpose_mode;
  LOWERING_WARN_RECORD_REASON(IsPermSupported(perm, transpose_mode) == true, node,
                              "Dims or perm is not supported, not lowering");
  x = loop::Transpose(x, dims, perm);
  loop::Store(node->GetOutDataAnchor(0), x).Realize();
  return GRAPH_SUCCESS;
}

graphStatus TryLowerBatchMatMulToVector(const NodePtr &node, const MatMulAttr &matmul_attr) {
  const auto x_anchor = node->GetInDataAnchor(0);
  const auto y_anchor = node->GetInDataAnchor(1);
  GE_ASSERT_NOTNULL(x_anchor);
  GE_ASSERT_NOTNULL(y_anchor);
  std::vector<ge::Expression> x_dims;
  LOWERING_WARN_RECORD_REASON((loop::GetBufferShape(x_anchor, x_dims) == GRAPH_SUCCESS), node,
                              "Failed to get 0-th input symbol");
  LOWERING_WARN_RECORD_REASON((x_dims.size() == 3U), node, "BatchMatMulV2 input x must be 3D, got rank %zu",
                              x_dims.size());
  std::vector<ge::Expression> y_dims;
  LOWERING_WARN_RECORD_REASON((loop::GetBufferShape(y_anchor, y_dims) == GRAPH_SUCCESS), node,
                              "Failed to get 1-th input symbol");
  LOWERING_WARN_RECORD_REASON((y_dims.size() == 3U), node, "BatchMatMulV2 input y must be 3D, got rank %zu",
                              y_dims.size());
  LOWERING_WARN_RECORD_REASON((node->GetInDataNodesAndAnchors().size() == 2U), node,
                              "Has optional inputs when trying to lowering to reduce.");

  bool transpose_a = matmul_attr.adj_x1 || matmul_attr.transpose_x1;
  bool transpose_b = matmul_attr.adj_x2 || matmul_attr.transpose_x2;
  LOWERING_WARN_RECORD_REASON(!transpose_a, node, "Input x1 transposed when trying to lowering to reduce.");
  int32_t offset = static_cast<int32_t>(matmul_attr.offset_x);
  LOWERING_WARN_RECORD_REASON((offset == 0), node, "Offset %d not 0 when trying to lowering to reduce.", offset);
  y_dims = transpose_b ? std::vector<ge::Expression>{y_dims[0], y_dims[2], y_dims[1]} : y_dims;
  const auto &batch_size = x_dims[0];
  const auto &m_size = x_dims[1];
  const auto &k_size = y_dims[1];
  const auto &n_size = y_dims[2];
  int64_t const_k = 0;
  LOWERING_WARN_RECORD_REASON(k_size.GetConstValue(const_k), node, "k %s not const when trying to lowering to reduce.",
                              k_size.Str().get());
  const int64_t max_k = AutoFuseConfig::LoweringConfig().max_k_for_vectorize_mm;
  LOWERING_WARN_RECORD_REASON((const_k <= max_k), node, "k %ld > %ld when trying to lowering to reduce.", const_k,
                              max_k);
  int64_t n_hint = 0;
  const bool n_is_one = (SymbolicUtils::StaticCheckEq(Symbol(1), n_size) == TriBool::kTrue) ||
                        (n_size.GetHint(n_hint) && n_hint == 1 && EXPECT_SYMBOL_EQ(Symbol(1), n_size));
  LOWERING_WARN_RECORD_REASON(n_is_one, node, "n %s is not 1 when trying to lowering to reduce.", n_size.Str().get());

  // [BS, M, K] * [BS, K, 1] -> [BS, M, 1]
  auto x = loop::Load(x_anchor);
  auto y = loop::Load(y_anchor);
  y = transpose_b ? y : loop::Permute(y, {0, 2, 1});  // [BS, K, 1] -> [BS, 1, K]
  // [BS, 1, K] -> [BS, M, K]
  y = loop::Broadcast(y, {batch_size, Symbol(1), k_size}, {batch_size, m_size, k_size});
  const auto z = loop::Mul(x, y);  // [BS, M, K] * [BS, M, K] -> [BS, M, K]
  if (SymbolicUtils::StaticCheckEq(k_size, Symbol(1)) == TriBool::kTrue) {
    loop::Store(node->GetOutDataAnchor(0), z);
    return GRAPH_SUCCESS;
  }
  loop::StoreReduction(loop::ReduceType::SUM, node->GetOutDataAnchor(0), z, {batch_size, m_size, k_size},
                       {2});  // [BS, M, K] -> [BS, M, 1]
  return GRAPH_SUCCESS;
}

graphStatus TryLowerMatMulToVector(const NodePtr &node, const MatMulAttr &matmul_attr) {
  const auto x_anchor = node->GetInDataAnchor(0);
  const auto y_anchor = node->GetInDataAnchor(1);
  GE_ASSERT_NOTNULL(x_anchor);
  GE_ASSERT_NOTNULL(y_anchor);
  std::vector<ge::Expression> x_dims;
  LOWERING_WARN_RECORD_REASON((loop::GetBufferShape(x_anchor, x_dims) == GRAPH_SUCCESS), node,
                              "Failed to get 0-th input symbol");
  LOWERING_WARN_RECORD_REASON((x_dims.size() == 2U), node, "MatMulV2 input x must be 2D, got rank %zu", x_dims.size());
  std::vector<ge::Expression> y_dims;
  LOWERING_WARN_RECORD_REASON((loop::GetBufferShape(y_anchor, y_dims) == GRAPH_SUCCESS), node,
                              "Failed to get 1-th input symbol");
  LOWERING_WARN_RECORD_REASON((y_dims.size() == 2U), node, "MatMulV2 input y must be 2D, got rank %zu", y_dims.size());
  LOWERING_WARN_RECORD_REASON((node->GetInDataNodesAndAnchors().size() == 2U), node,
                              "Has optional inputs when trying to lowering to reduce.");

  bool transpose_a = matmul_attr.adj_x1 || matmul_attr.transpose_x1;
  bool transpose_b = matmul_attr.adj_x2 || matmul_attr.transpose_x2;
  LOWERING_WARN_RECORD_REASON(!transpose_a, node, "Input x1 transposed when trying to lowering to reduce.");
  int32_t offset = static_cast<int32_t>(matmul_attr.offset_x);
  LOWERING_WARN_RECORD_REASON((offset == 0), node, "Offset %d not 0 when trying to lowering to reduce.", offset);
  y_dims = transpose_b ? std::vector<ge::Expression>{y_dims[1], y_dims[0]} : y_dims;
  const auto &m_size = x_dims[0];
  const auto &k_size = y_dims[0];
  const auto &n_size = y_dims[1];
  int64_t const_k = 0;
  LOWERING_WARN_RECORD_REASON(k_size.GetConstValue(const_k), node, "k %s not const when trying to lowering to reduce.",
                              k_size.Str().get());
  const int64_t max_k = AutoFuseConfig::LoweringConfig().max_k_for_vectorize_mm;
  LOWERING_WARN_RECORD_REASON((const_k <= max_k), node, "k %ld > %ld when trying to lowering to reduce.", const_k,
                              max_k);
  int64_t n_hint = 0;
  const bool n_is_one = (SymbolicUtils::StaticCheckEq(Symbol(1), n_size) == TriBool::kTrue) ||
                        (n_size.GetHint(n_hint) && n_hint == 1 && EXPECT_SYMBOL_EQ(Symbol(1), n_size));
  LOWERING_WARN_RECORD_REASON(n_is_one, node, "n %s is not 1 when trying to lowering to reduce.", n_size.Str().get());

  // [M, K] * [K, 1] -> [M, 1]
  auto x = loop::Load(x_anchor);
  auto y = loop::Load(y_anchor);
  y = transpose_b ? y : loop::Permute(y, {1, 0});  // [K, 1] -> [1, K]
  // [1, K] -> [M, K]
  y = loop::Broadcast(y, {Symbol(1), k_size}, {m_size, k_size});
  const auto z = loop::Mul(x, y);  // [M, K] * [M, K] -> [M, K]
  if (SymbolicUtils::StaticCheckEq(k_size, Symbol(1)) == TriBool::kTrue) {
    loop::Store(node->GetOutDataAnchor(0), z);
    return GRAPH_SUCCESS;
  }
  loop::StoreReduction(loop::ReduceType::SUM, node->GetOutDataAnchor(0), z, {m_size, k_size}, {1});  // [M, K] -> [M, 1]
  return GRAPH_SUCCESS;
}

constexpr int64_t kMatMulFp32VectorMode = 0x20;

int64_t GetMatMulImplMode(const OpDescPtr &op_desc, int64_t mode) {
  if (AttrUtils::GetInt(op_desc, "opImplMode", mode)) {
    return mode;
  }
  // The original MatMul carries its mode in graph attributes.
  (void)AttrUtils::GetInt(op_desc, "_op_impl_mode_enum", mode);
  std::string npu_arch;
  if (ge::GetAutofusePlatform(npu_arch) != GRAPH_SUCCESS ||
      (npu_arch != "3510" && npu_arch != "9201" && npu_arch != "9202")) {
    return mode;
  }
  constexpr int64_t kMatMulHf32Mode = 0x40;
  constexpr int64_t kMatMulFp32CubeMode = 0x2;
  if ((mode & kMatMulHf32Mode) != 0) {
    return kMatMulHf32Mode;
  }
  bool fp32_high_precision = mode == kMatMulFp32VectorMode;
  (void)AttrUtils::GetBool(op_desc, "_op_fp32_high_precision", fp32_high_precision);
  return fp32_high_precision ? kMatMulFp32VectorMode : kMatMulFp32CubeMode;
}

graphStatus InnerLowerMatMul(const NodePtr &node, bool is_batch) {
  MatMulAttr matmul_attr;
  matmul_attr.is_batch = is_batch;
  (void)AttrUtils::GetBool(node->GetOpDesc(), "transpose_x1", matmul_attr.transpose_x1);
  (void)AttrUtils::GetBool(node->GetOpDesc(), "transpose_x2", matmul_attr.transpose_x2);
  (void)AttrUtils::GetInt(node->GetOpDesc(), "offset_x", matmul_attr.offset_x);
  (void)AttrUtils::GetBool(node->GetOpDesc(), "adj_x1", matmul_attr.adj_x1);
  (void)AttrUtils::GetBool(node->GetOpDesc(), "adj_x2", matmul_attr.adj_x2);

  if (is_batch) {
    bool enable_hf32 = false;
    (void)AttrUtils::GetBool(node->GetOpDesc(), "enable_hf32", enable_hf32);
    matmul_attr.enable_hf32 = static_cast<int64_t>(enable_hf32);
    if (TryLowerBatchMatMulToVector(node, matmul_attr) == GRAPH_SUCCESS) {
      GELOGI("batch matmul lowering to elemwise.");
      return GRAPH_SUCCESS;
    }
  } else {
    matmul_attr.enable_hf32 = GetMatMulImplMode(node->GetOpDesc(), matmul_attr.enable_hf32);
    // Keep explicit FP32 vector mode on native tiling, including unit-N MatMul.
    if (matmul_attr.enable_hf32 != kMatMulFp32VectorMode &&
        TryLowerMatMulToVector(node, matmul_attr) == GRAPH_SUCCESS) {
      GELOGI("matmul lowering to elemwise.");
      return GRAPH_SUCCESS;
    }
  }

  auto desc = node->GetOpDesc()->GetOutputDescPtr(0);
  GE_ASSERT_NOTNULL(desc);
  matmul_attr.output_dtype = desc->GetDataType();

  ge::Tensor bias_tensor;
  ge::Tensor offset_w_tensor;
  const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
  auto bias_index = node->GetOpDesc()->GetInputIndexByName("bias");
  if (bias_index >= 0) {
    const auto bias_anchor = node->GetInDataAnchor(bias_index);
    GE_ASSERT_NOTNULL(bias_anchor);
    if (bias_anchor->GetPeerOutAnchor() != nullptr) {
      matmul_attr.has_bias = true;
    }
  }
  auto offset_w_index = node->GetOpDesc()->GetInputIndexByName("offset_w");
  if (offset_w_index >= 0) {
    const auto offset_w_anchor = node->GetInDataAnchor(offset_w_index);
    GE_ASSERT_NOTNULL(offset_w_anchor);
    if (offset_w_anchor->GetPeerOutAnchor() != nullptr) {
      matmul_attr.has_offset_w = true;
    }
  }

  std::vector<ge::InDataAnchorPtr> inputs;
  for (const auto &in_anchor : node->GetAllInDataAnchors()) {
    GE_ASSERT_NOTNULL(in_anchor);
    if (in_anchor->GetPeerOutAnchor() == nullptr) {
      continue;
    }
    inputs.emplace_back(in_anchor);
  }
  GELOGI(
      "matmul input info, is_batch=%d, transpose_x1=%d, transpose_x2=%d, offset_x=%ld, enable_hf32=%ld, adj_x1=%d, "
      "adj_x2=%d, input num=%zu, has_bias=%d, "
      "has_offset_w=%d.",
      matmul_attr.is_batch, matmul_attr.transpose_x1, matmul_attr.transpose_x2, matmul_attr.offset_x,
      matmul_attr.enable_hf32, matmul_attr.adj_x1, matmul_attr.adj_x2, inputs.size(), matmul_attr.has_bias,
      matmul_attr.has_offset_w);
  loop::StoreMatMul(node->GetOutDataAnchor(0), inputs, matmul_attr);
  return GRAPH_SUCCESS;
}

graphStatus LowerMatMul(const NodePtr &node) {
  return InnerLowerMatMul(node, false);
}

graphStatus BatchLowerMatMul(const NodePtr &node) {
  return InnerLowerMatMul(node, true);
}

namespace {
void BuildConv2DAttr(const OpDescPtr &op_desc, Conv2DAttr &conv2d_attr) {
  (void)AttrUtils::GetListInt(op_desc, "strides", conv2d_attr.strides);
  (void)AttrUtils::GetListInt(op_desc, "pads", conv2d_attr.pads);
  (void)AttrUtils::GetListInt(op_desc, "dilations", conv2d_attr.dilations);
  (void)AttrUtils::GetInt(op_desc, "groups", conv2d_attr.groups);
  (void)AttrUtils::GetStr(op_desc, "data_format", conv2d_attr.data_format);
  (void)AttrUtils::GetInt(op_desc, "offset_x", conv2d_attr.offset_x);
  (void)AttrUtils::GetStr(op_desc, "pad_mode", conv2d_attr.pad_mode);
  (void)AttrUtils::GetStr(op_desc, "padding", conv2d_attr.pad_mode);
  (void)AttrUtils::GetBool(op_desc, "enable_hf32", conv2d_attr.enable_hf32);
  (void)AttrUtils::GetInt(op_desc, "fixed_shift_value", conv2d_attr.fixed_shift_value);
  // ExtendConv2D 独有属性；Conv2DV2 上 GetStr 失败时保持默认 "rint"。
  (void)AttrUtils::GetStr(op_desc, "round_mode", conv2d_attr.round_mode);
}

graphStatus GetConv2DDims(const NodePtr &node, const ge::InDataAnchorPtr &x_anchor,
                          const ge::InDataAnchorPtr &w_anchor) {
  std::vector<Expression> x_dims;
  std::vector<Expression> w_dims;
  auto ret = loop::GetBufferShape(x_anchor, x_dims);
  LOWERING_WARN_RECORD_REASON(ret == GRAPH_SUCCESS, node, "Failed to get input x shape for node %s",
                              node->GetNamePtr());
  LOWERING_WARN_RECORD_REASON(x_dims.size() == 4U, node, "Conv2D input x must be 4D for node %s", node->GetNamePtr());

  ret = loop::GetBufferShape(w_anchor, w_dims);
  LOWERING_WARN_RECORD_REASON(ret == GRAPH_SUCCESS, node, "Failed to get filter shape for node %s", node->GetNamePtr());
  LOWERING_WARN_RECORD_REASON(w_dims.size() == 4U, node, "Conv2D filter must be 4D for node %s", node->GetNamePtr());
  return GRAPH_SUCCESS;
}

void SetConv2DBiasAndOffsetW(const NodePtr &node, const OpDescPtr &op_desc, Conv2DAttr &conv2d_attr) {
  auto bias_index = op_desc->GetInputIndexByName("bias");
  if (bias_index >= 0) {
    const auto bias_anchor = node->GetInDataAnchor(bias_index);
    if (bias_anchor != nullptr && bias_anchor->GetPeerOutAnchor() != nullptr) {
      conv2d_attr.has_bias = true;
    }
  }

  auto offset_w_index = op_desc->GetInputIndexByName("offset_w");
  if (offset_w_index >= 0) {
    const auto offset_w_anchor = node->GetInDataAnchor(offset_w_index);
    if (offset_w_anchor != nullptr && offset_w_anchor->GetPeerOutAnchor() != nullptr) {
      conv2d_attr.has_offset_w = true;
    }
  }
}

void SetExtendConv2DFixpipeParams(const NodePtr &node, const OpDescPtr &op_desc, Conv2DAttr &conv2d_attr) {
  // ExtendConv2D 通过可选 scale0 开启 fixpipe quant/dequant 路径。
  auto scale0_index = op_desc->GetInputIndexByName("scale0");
  if (scale0_index >= 0) {
    const auto scale0_anchor = node->GetInDataAnchor(scale0_index);
    if (scale0_anchor != nullptr && scale0_anchor->GetPeerOutAnchor() != nullptr) {
      conv2d_attr.has_scale0 = true;
    }
  }
}

std::vector<ge::InDataAnchorPtr> CollectConv2DInputs(const NodePtr &node) {
  // 仅收集已连接输入。ExtendConv2D 空槽由后端按 has_bias(2)/has_scale0(4) 还原，不再传 nullptr_inputs_index。
  std::vector<ge::InDataAnchorPtr> inputs;
  for (const auto &in_anchor : node->GetAllInDataAnchors()) {
    GE_ASSERT_NOTNULL(in_anchor);
    if (in_anchor->GetPeerOutAnchor() == nullptr) {
      continue;
    }
    inputs.emplace_back(in_anchor);
  }
  return inputs;
}
}  // anonymous namespace

// Conv2DV2 / ExtendConv2D 共用 lowering；is_extend_conv2d 决定 ASCIR 算子变体与扩展属性。
graphStatus InnerLowerConv2D(const NodePtr &node, bool is_extend_conv2d) {
  const auto x_anchor = node->GetInDataAnchor(0);
  const auto w_anchor = node->GetInDataAnchor(1);
  GE_ASSERT_NOTNULL(x_anchor);
  GE_ASSERT_NOTNULL(w_anchor);

  GE_WARN_ASSERT(GetConv2DDims(node, x_anchor, w_anchor) == GRAPH_SUCCESS,
                 "Skip lowering node %s, as: Failed to get dims.", node->GetNamePtr());

  Conv2DAttr conv2d_attr;
  auto op_desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op_desc);

  conv2d_attr.is_extend_conv2d = is_extend_conv2d;
  BuildConv2DAttr(op_desc, conv2d_attr);
  SetConv2DBiasAndOffsetW(node, op_desc, conv2d_attr);
  if (is_extend_conv2d) {
    (void)AttrUtils::GetBool(op_desc, "enable_relu0", conv2d_attr.enable_relu0);
    SetExtendConv2DFixpipeParams(node, op_desc, conv2d_attr);
  }
  auto output_desc = op_desc->GetOutputDescPtr(0);
  GE_ASSERT_NOTNULL(output_desc);
  conv2d_attr.output_dtype = output_desc->GetDataType();

  auto inputs = CollectConv2DInputs(node);

  GELOGI(
      "Conv2D lowering: output_dtype=%s, strides=[%s], pads=[%s], dilations=[%s], "
      "groups=%ld, data_format=%s, offset_x=%ld, pad_mode=%s, enable_hf32=%d, fixed_shift_value=%ld, has_bias=%d, "
      "has_scale0=%d, "
      "has_offset_w=%d, is_extend_conv2d=%d",
      TypeUtils::DataTypeToSerialString(conv2d_attr.output_dtype).c_str(), loop::StrJoin(conv2d_attr.strides).c_str(),
      loop::StrJoin(conv2d_attr.pads).c_str(), loop::StrJoin(conv2d_attr.dilations).c_str(), conv2d_attr.groups,
      conv2d_attr.data_format.c_str(), conv2d_attr.offset_x, conv2d_attr.pad_mode.c_str(), conv2d_attr.enable_hf32,
      conv2d_attr.fixed_shift_value, conv2d_attr.has_bias, conv2d_attr.has_scale0, conv2d_attr.has_offset_w,
      conv2d_attr.is_extend_conv2d);

  auto kernel_box = loop::StoreConv2D(node->GetOutDataAnchor(0), inputs, conv2d_attr);
  // ExtendConv2D 的 y1 常未连接；lowering 只写 y0。未使用输出若不占位，GetKernelBox 会生成 Extern，
  // PostProcess 会把整节点 Fallback。这里只给未使用输出挂 非Extern 占位，不改变公共收集函数。
  for (const auto &out_anchor : node->GetAllOutDataAnchors()) {
    if (out_anchor == nullptr || out_anchor->GetIdx() == 0 || out_anchor->GetPeerInDataNodesSize() != 0U) {
      GELOGI("Check ignored-output skip on node %s: idx=%d, peer_in_nodes=%u", node->GetNamePtr(), out_anchor->GetIdx(),
             out_anchor->GetPeerInDataNodesSize());
      continue;
    }
    (void)loop::StoreIgnoredOutput(out_anchor);
    GELOGI("StoreIgnoredOutput on node %s: idx=%d", node->GetNamePtr(), out_anchor->GetIdx());
  }
  return GRAPH_SUCCESS;
}

bool IsNormDtype(const DataType dtype) {
  return dtype == DT_FLOAT16 || dtype == DT_BF16 || dtype == DT_FLOAT;
}

graphStatus ValidateBNTrainingUpdateV3Inputs(const NodePtr &node, float &epsilon) {
  constexpr size_t kBNTrainingUpdateV3Count = 5U;
  GE_ASSERT_NOTNULL(node);
  const auto op = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op);
  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == kBNTrainingUpdateV3Count &&
                                  node->GetAllOutDataAnchorsSize() == kBNTrainingUpdateV3Count,
                              node, "BNTrainingUpdateV3 requires five inputs and outputs");
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetFloat(op, "epsilon", epsilon) && std::isfinite(epsilon), node,
                              "BNTrainingUpdateV3 epsilon is invalid");
  for (size_t i = 0; i < kBNTrainingUpdateV3Count; ++i) {
    const auto input = node->GetInDataAnchor(i);
    LOWERING_WARN_RECORD_REASON(
        input != nullptr && input->GetPeerOutAnchor() != nullptr && node->GetOutDataAnchor(i) != nullptr, node,
        "BNTrainingUpdateV3 input or output %zu is unavailable", i);
    const auto out_desc = loop::GetBufferDesc(node->GetOutDataAnchor(i).get());
    bool reuse_input = false;
    LOWERING_WARN_RECORD_REASON(
        out_desc != nullptr && TensorUtils::GetReuseInput(*out_desc, reuse_input) == GRAPH_SUCCESS && !reuse_input,
        node, "BNTrainingUpdateV3 output %zu reuses an input", i);
  }
  return GRAPH_SUCCESS;
}

graphStatus ValidateBNTrainingUpdateV3Shape(const NodePtr &node, std::vector<Expression> &dims, size_t &channel,
                                            int64_t &count) {
  const auto x_anchor = node->GetInDataAnchor(0);
  const auto x_desc = loop::GetBufferDesc(x_anchor->GetPeerOutAnchor().get());
  const auto y_desc = loop::GetBufferDesc(node->GetOutDataAnchor(0).get());
  LOWERING_WARN_RECORD_REASON(x_desc != nullptr && y_desc != nullptr, node,
                              "BNTrainingUpdateV3 x/y descriptor is invalid");
  const auto x_dtype = x_desc->GetDataType();
  LOWERING_WARN_RECORD_REASON(
      (x_dtype == DT_FLOAT16 || x_dtype == DT_BF16 || x_dtype == DT_FLOAT) && x_dtype == y_desc->GetDataType(), node,
      "BNTrainingUpdateV3 x/y dtype is invalid");
  const auto format = x_desc->GetOriginFormat();
  const auto storage_format = x_desc->GetFormat();
  LOWERING_WARN_RECORD_REASON(
      (storage_format == FORMAT_ND || storage_format == FORMAT_NCHW || storage_format == FORMAT_NHWC) &&
          (format == FORMAT_ND || format == FORMAT_NCHW || format == FORMAT_NHWC),
      node, "BNTrainingUpdateV3 origin format is unsupported");
  std::vector<Expression> y_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(x_anchor, dims) == GRAPH_SUCCESS &&
                                  loop::GetBufferShape(node->GetOutDataAnchor(0), y_dims) == GRAPH_SUCCESS &&
                                  dims.size() >= 2U && dims.size() <= 8U && dims.size() == y_dims.size(),
                              node, "BNTrainingUpdateV3 x/y shape is invalid");
  channel = format == FORMAT_NHWC ? dims.size() - 1U : 1U;
  for (size_t i = 0; i < dims.size(); ++i) {
    int64_t dim = 0;
    LOWERING_WARN_RECORD_REASON(dims[i].IsConstExpr() && dims[i].GetConstValue(dim) && dim > 0 &&
                                    SymbolicUtils::StaticCheckEq(dims[i], y_dims[i]) == TriBool::kTrue,
                                node, "BNTrainingUpdateV3 requires matching positive static shapes");
    if (i != channel) {
      LOWERING_WARN_RECORD_REASON(count <= std::numeric_limits<int64_t>::max() / dim, node,
                                  "BNTrainingUpdateV3 element count overflows");
      count *= dim;
    }
  }
  return GRAPH_SUCCESS;
}

graphStatus ValidateBNTrainingUpdateV3Stats(const NodePtr &node, const Expression &channel_dim) {
  constexpr size_t kBNTrainingUpdateV3Count = 5U;
  for (size_t i = 1; i < kBNTrainingUpdateV3Count; ++i) {
    const auto input = node->GetInDataAnchor(i);
    const auto input_desc = loop::GetBufferDesc(input->GetPeerOutAnchor().get());
    const auto output = node->GetOutDataAnchor(i);
    const auto output_desc = loop::GetBufferDesc(output.get());
    std::vector<Expression> input_dims;
    std::vector<Expression> output_dims;
    LOWERING_WARN_RECORD_REASON(
        input_desc != nullptr && output_desc != nullptr && input_desc->GetDataType() == DT_FLOAT &&
            output_desc->GetDataType() == DT_FLOAT && loop::GetBufferShape(input, input_dims) == GRAPH_SUCCESS &&
            loop::GetBufferShape(output, output_dims) == GRAPH_SUCCESS && input_dims.size() == 1U &&
            output_dims.size() == 1U && SymbolicUtils::StaticCheckEq(input_dims[0], channel_dim) == TriBool::kTrue &&
            SymbolicUtils::StaticCheckEq(output_dims[0], channel_dim) == TriBool::kTrue,
        node, "BNTrainingUpdateV3 statistics shape or dtype is invalid");
  }
  return GRAPH_SUCCESS;
}

graphStatus LowerBNTrainingUpdateV3(const NodePtr &node) {
  constexpr size_t kSumInput = 1U;
  constexpr size_t kSquareSumInput = 2U;
  constexpr size_t kScaleInput = 3U;
  constexpr size_t kOffsetInput = 4U;
  constexpr size_t kYOutput = 0U;
  constexpr size_t kBatchMeanOutput = 1U;
  constexpr size_t kBatchVarianceOutput = 2U;
  constexpr size_t kReserveMeanOutput = 3U;
  constexpr size_t kReserveVarianceOutput = 4U;
  float epsilon = 0.0F;
  std::vector<Expression> dims;
  size_t channel = 0U;
  int64_t count = 1;
  GE_WARN_ASSERT_GRAPH_SUCCESS(ValidateBNTrainingUpdateV3Inputs(node, epsilon));
  GE_WARN_ASSERT_GRAPH_SUCCESS(ValidateBNTrainingUpdateV3Shape(node, dims, channel, count));
  GE_WARN_ASSERT_GRAPH_SUCCESS(ValidateBNTrainingUpdateV3Stats(node, dims[channel]));
  const auto x_dtype = loop::GetBufferDesc(node->GetInDataAnchor(0)->GetPeerOutAnchor().get())->GetDataType();
  const auto recip = static_cast<float>(1.0 / static_cast<double>(count));
  const auto correction =
      count == 1 ? 0.0F : static_cast<float>(static_cast<double>(count) / static_cast<double>(count - 1));
  const auto r = ScalarBroadcast2Size(ToPrecString(recip, 20), DT_FLOAT, 1U);
  const auto q = ScalarBroadcast2Size(ToPrecString(correction, 20), DT_FLOAT, 1U);
  const auto eps = ScalarBroadcast2Size(ToPrecString(epsilon, 20), DT_FLOAT, 1U);
  const auto mean = loop::Mul(loop::Load(node->GetInDataAnchor(kSumInput)), r);
  const auto variance =
      loop::Sub(loop::Mul(loop::Load(node->GetInDataAnchor(kSquareSumInput)), r), loop::Mul(mean, mean));
  const auto multiplier =
      loop::TrueDiv(loop::Load(node->GetInDataAnchor(kScaleInput)), loop::Sqrt(loop::Add(variance, eps)));
  const auto addend = loop::Sub(loop::Load(node->GetInDataAnchor(kOffsetInput)), loop::Mul(multiplier, mean));
  std::vector<loop::BroadcastOp::DimKind> broadcast(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  broadcast[channel] = loop::BroadcastOp::DimKind::NORMAL;
  auto x = loop::Load(node->GetInDataAnchor(0));
  if (x_dtype != DT_FLOAT) {
    x = loop::Cast(x, DT_FLOAT);
  }
  auto y = loop::Add(loop::Mul(x, loop::Broadcast(multiplier, broadcast)), loop::Broadcast(addend, broadcast));
  if (x_dtype != DT_FLOAT) {
    y = loop::Cast(y, x_dtype);
  }
  (void)loop::Store(node->GetOutDataAnchor(kYOutput), y);
  (void)loop::Store(node->GetOutDataAnchor(kBatchMeanOutput), mean);
  (void)loop::Store(node->GetOutDataAnchor(kBatchVarianceOutput), loop::Mul(variance, q));
  (void)loop::Store(node->GetOutDataAnchor(kReserveMeanOutput), mean);
  (void)loop::Store(node->GetOutDataAnchor(kReserveVarianceOutput), variance);
  return GRAPH_SUCCESS;
}

graphStatus LowerBatchNorm(const NodePtr &node) {
  constexpr size_t kInferenceMeanInputIndex = 3U;
  constexpr size_t kInferenceVarianceInputIndex = 4U;
  constexpr size_t kInputCount = 5U;
  constexpr size_t kFirstStatisticsOutputIndex = 1U;
  constexpr size_t kOutputCount = 6U;
  constexpr size_t kRank4D = 4U;
  constexpr size_t kRank5D = 5U;
  GE_ASSERT_NOTNULL(node);
  LOWERING_WARN_RECORD_REASON(
      node->GetAllInDataAnchorsSize() == kInputCount && node->GetAllOutDataAnchorsSize() == kOutputCount, node,
      "BatchNorm requires five input slots and six outputs");
  bool training = false;
  float epsilon = 0.0F;
  std::string format;
  const auto desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(desc);
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetBool(desc, "is_training", training) &&
                                  AttrUtils::GetFloat(desc, "epsilon", epsilon) && std::isfinite(epsilon) &&
                                  epsilon >= 0.0F && AttrUtils::GetStr(desc, "data_format", format),
                              node, "BatchNorm attributes are invalid");
  // 对训练态和推理态的三个必选输入进行校验
  for (size_t i = 0U; i < kInferenceMeanInputIndex; ++i) {
    const auto anchor = node->GetInDataAnchor(i);
    LOWERING_WARN_RECORD_REASON(anchor != nullptr && anchor->GetPeerOutAnchor() != nullptr, node,
                                "BatchNorm required input %zu is missing", i);
  }
  // 推理态要求连接 mean 和 variance；训练态要求这两个输入不连接。
  for (size_t i = kInferenceMeanInputIndex; i < kInputCount; ++i) {
    const auto anchor = node->GetInDataAnchor(i);
    LOWERING_WARN_RECORD_REASON(anchor != nullptr && (anchor->GetPeerOutAnchor() != nullptr) != training, node,
                                "BatchNorm statistics inputs do not match training mode");
  }
  // 对非y的输出进行校验，确保没有消费者
  for (size_t i = kFirstStatisticsOutputIndex; i < kOutputCount; ++i) {
    const auto anchor = node->GetOutDataAnchor(i);
    LOWERING_WARN_RECORD_REASON(anchor->GetPeerInDataNodesSize() == 0U, node,
                                "BatchNorm statistics output %zu has consumers", i);
  }
  const auto x_anchor = node->GetInDataAnchor(0);
  const auto x_desc = loop::GetBufferDesc(x_anchor->GetPeerOutAnchor().get());
  const auto y_desc = loop::GetBufferDesc(node->GetOutDataAnchor(0).get());
  LOWERING_WARN_RECORD_REASON(x_desc != nullptr && y_desc != nullptr && IsNormDtype(x_desc->GetDataType()) &&
                                  y_desc->GetDataType() == x_desc->GetDataType(),
                              node, "BatchNorm x/y dtype is unsupported");
  std::vector<Expression> x_dims;
  std::vector<Expression> y_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(x_anchor, x_dims) == GRAPH_SUCCESS &&
                                  loop::GetBufferShape(node->GetOutDataAnchor(0), y_dims) == GRAPH_SUCCESS &&
                                  (x_dims.size() == kRank4D || x_dims.size() == kRank5D) &&
                                  y_dims.size() == x_dims.size(),
                              node, "BatchNorm x/y rank is invalid");
  const bool channel_last =
      (x_dims.size() == kRank4D && format == "NHWC") || (x_dims.size() == kRank5D && format == "NDHWC");
  const bool channel_first =
      (x_dims.size() == kRank4D && format == "NCHW") || (x_dims.size() == kRank5D && format == "NCDHW");
  LOWERING_WARN_RECORD_REASON(channel_last || channel_first, node, "BatchNorm data_format is invalid for rank");
  const size_t channel = channel_last ? x_dims.size() - 1U : 1U;
  for (size_t i = 0U; i < x_dims.size(); ++i) {
    LOWERING_WARN_RECORD_REASON(SymbolicUtils::StaticCheckEq(x_dims[i], y_dims[i]) == TriBool::kTrue, node,
                                "BatchNorm y shape differs from x at dim %zu", i);
  }
  for (size_t i = 1U; i < (training ? kInferenceMeanInputIndex : kInputCount); ++i) {
    const auto anchor = node->GetInDataAnchor(i);
    const auto input_desc = loop::GetBufferDesc(anchor->GetPeerOutAnchor().get());
    std::vector<Expression> dims;
    LOWERING_WARN_RECORD_REASON(input_desc != nullptr && input_desc->GetDataType() == DT_FLOAT &&
                                    loop::GetBufferShape(anchor, dims) == GRAPH_SUCCESS && dims.size() == 1U &&
                                    SymbolicUtils::StaticCheckEq(dims[0], x_dims[channel]) == TriBool::kTrue,
                                node, "BatchNorm input %zu dtype or shape is invalid", i);
  }
  for (size_t i = kFirstStatisticsOutputIndex; i < kOutputCount; ++i) {
    const auto anchor = node->GetOutDataAnchor(i);
    const auto output_desc = loop::GetBufferDesc(anchor.get());
    std::vector<Expression> dims;
    LOWERING_WARN_RECORD_REASON(
        output_desc != nullptr && output_desc->GetDataType() == DT_FLOAT &&
            loop::GetBufferShape(anchor, dims) == GRAPH_SUCCESS && dims.size() == 1U &&
            SymbolicUtils::StaticCheckEq(dims[0], i == 5U ? Symbol(1) : x_dims[channel]) == TriBool::kTrue,
        node, "BatchNorm output %zu dtype or shape is invalid", i);
  }
  auto x = loop::Load(x_anchor);
  if (x_desc->GetDataType() != DT_FLOAT) {
    x = loop::Cast(x, DT_FLOAT);
  }
  std::vector<loop::BroadcastOp::DimKind> broadcast(x_dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  broadcast[channel] = loop::BroadcastOp::DimKind::NORMAL;
  auto scale = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), broadcast);
  auto offset = loop::Broadcast(loop::Load(node->GetInDataAnchor(2)), broadcast);
  loop::LoopVar mean;
  loop::LoopVar variance;
  if (training) {
    std::vector<int64_t> axes;
    for (size_t i = 0U; i < x_dims.size(); ++i) {
      if (i != channel && SymbolicUtils::StaticCheckEq(x_dims[i], Symbol(1)) != TriBool::kTrue) {
        axes.emplace_back(static_cast<int64_t>(i));
      }
    }
    mean = axes.empty() ? x : loop::ReduceThenBroadcast(loop::ReduceType::MEAN, x, axes);
    auto centered = loop::Sub(x, mean);
    auto square = loop::Mul(centered, centered);
    variance = axes.empty() ? square : loop::ReduceThenBroadcast(loop::ReduceType::MEAN, square, axes);
  } else {
    mean = loop::Broadcast(loop::Load(node->GetInDataAnchor(kInferenceMeanInputIndex)), broadcast);
    variance = loop::Broadcast(loop::Load(node->GetInDataAnchor(kInferenceVarianceInputIndex)), broadcast);
  }
  auto eps = ScalarBroadcast2Size(ToPrecString(epsilon, 20), DT_FLOAT, x_dims.size());
  auto y = loop::Add(loop::Mul(loop::Mul(loop::Sub(x, mean), loop::Rsqrt(loop::Add(variance, eps))), scale), offset);
  if (y_desc->GetDataType() != DT_FLOAT) {
    y = loop::Cast(y, y_desc->GetDataType());
  }
  (void)loop::Store(node->GetOutDataAnchor(0), y);
  for (size_t i = kFirstStatisticsOutputIndex; i < kOutputCount; ++i) {
    (void)loop::StoreIgnoredOutput(node->GetOutDataAnchor(i));
  }
  return GRAPH_SUCCESS;
}

graphStatus LowerRmsNorm(const NodePtr &node) {
  GE_ASSERT_NOTNULL(node);
  const auto desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(desc);
  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == 2U && node->GetAllOutDataAnchorsSize() == 2U, node,
                              "RmsNorm requires two inputs and two outputs");
  const auto x_anchor = node->GetInDataAnchor(0);
  const auto gamma_anchor = node->GetInDataAnchor(1);
  const auto y_anchor = node->GetOutDataAnchor(0);
  const auto rstd_anchor = node->GetOutDataAnchor(1);
  LOWERING_WARN_RECORD_REASON(x_anchor != nullptr && gamma_anchor != nullptr && y_anchor != nullptr &&
                                  rstd_anchor != nullptr && x_anchor->GetPeerOutAnchor() != nullptr &&
                                  gamma_anchor->GetPeerOutAnchor() != nullptr,
                              node, "RmsNorm input or output is not available");
  LOWERING_WARN_RECORD_REASON(rstd_anchor->GetPeerInDataNodesSize() == 0U, node, "RmsNorm rstd output has consumers");
  const auto x_desc = loop::GetBufferDesc(x_anchor->GetPeerOutAnchor().get());
  const auto gamma_desc = loop::GetBufferDesc(gamma_anchor->GetPeerOutAnchor().get());
  const auto y_desc = loop::GetBufferDesc(y_anchor.get());
  const auto rstd_desc = loop::GetBufferDesc(rstd_anchor.get());
  LOWERING_WARN_RECORD_REASON(x_desc != nullptr && gamma_desc != nullptr && y_desc != nullptr && rstd_desc != nullptr,
                              node, "RmsNorm TensorDesc is null");
  LOWERING_WARN_RECORD_REASON(IsNormDtype(x_desc->GetDataType()) && IsNormDtype(gamma_desc->GetDataType()) &&
                                  IsNormDtype(y_desc->GetDataType()) && rstd_desc->GetDataType() == DT_FLOAT,
                              node, "RmsNorm dtype does not match GE OP Proto");
  float epsilon = 0.0F;
  LOWERING_WARN_RECORD_REASON(
      AttrUtils::GetFloat(desc, "epsilon", epsilon) && std::isfinite(epsilon) && epsilon >= 0.0F, node,
      "RmsNorm epsilon must be finite and non-negative");

  std::vector<Expression> x_dims;
  std::vector<Expression> gamma_dims;
  std::vector<Expression> y_dims;
  std::vector<Expression> rstd_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(x_anchor, x_dims) == GRAPH_SUCCESS &&
                                  loop::GetBufferShape(gamma_anchor, gamma_dims) == GRAPH_SUCCESS &&
                                  loop::GetBufferShape(y_anchor, y_dims) == GRAPH_SUCCESS &&
                                  loop::GetBufferShape(rstd_anchor, rstd_dims) == GRAPH_SUCCESS,
                              node, "RmsNorm symbolic shape is unavailable");
  LOWERING_WARN_RECORD_REASON(!x_dims.empty() && !gamma_dims.empty() && gamma_dims.size() <= x_dims.size() &&
                                  y_dims.size() == x_dims.size() && rstd_dims.size() == x_dims.size(),
                              node, "RmsNorm rank is invalid");
  const auto norm_axis = x_dims.size() - gamma_dims.size();
  for (size_t i = 0U; i < x_dims.size(); ++i) {
    LOWERING_WARN_RECORD_REASON(SymbolicUtils::StaticCheckEq(x_dims[i], y_dims[i]) == TriBool::kTrue, node,
                                "RmsNorm y shape differs from x at dim %zu", i);
    const auto expected = i < norm_axis ? x_dims[i] : Symbol(1);
    LOWERING_WARN_RECORD_REASON(SymbolicUtils::StaticCheckEq(expected, rstd_dims[i]) == TriBool::kTrue, node,
                                "RmsNorm rstd shape is invalid at dim %zu", i);
  }
  for (size_t i = 0U; i < gamma_dims.size(); ++i) {
    LOWERING_WARN_RECORD_REASON(SymbolicUtils::StaticCheckEq(gamma_dims[i], x_dims[norm_axis + i]) == TriBool::kTrue ||
                                    SymbolicUtils::StaticCheckEq(gamma_dims[i], Symbol(1)) == TriBool::kTrue,
                                node, "RmsNorm gamma cannot broadcast to x at dim %zu", i);
  }

  auto x = loop::Load(x_anchor);
  if (x_desc->GetDataType() != DT_FLOAT) {
    x = loop::Cast(x, DT_FLOAT);
  }
  auto gamma = loop::Load(gamma_anchor);
  if (gamma_desc->GetDataType() != DT_FLOAT) {
    gamma = loop::Cast(gamma, DT_FLOAT);
  }
  std::vector<int64_t> axes;
  for (size_t i = norm_axis; i < x_dims.size(); ++i) {
    if (SymbolicUtils::StaticCheckEq(x_dims[i], Symbol(1)) != TriBool::kTrue) {
      axes.emplace_back(static_cast<int64_t>(i));
    }
  }
  auto square = loop::Mul(x, x);
  auto mean_sq = axes.empty() ? square : loop::ReduceThenBroadcast(loop::ReduceType::MEAN, square, axes);
  auto eps = ScalarBroadcast2Size(ToPrecString(epsilon, 20), DT_FLOAT, x_dims.size());
  auto rstd = loop::Rsqrt(loop::Add(mean_sq, eps));
  gamma = loop::Broadcast(gamma, gamma_dims, x_dims);
  auto y = loop::Mul(loop::Mul(x, rstd), gamma);
  if (y_desc->GetDataType() != DT_FLOAT) {
    y = loop::Cast(y, y_desc->GetDataType());
  }
  (void)loop::Store(y_anchor, y);
  (void)loop::StoreIgnoredOutput(rstd_anchor);
  return GRAPH_SUCCESS;
}

graphStatus LowerLayerNorm(const NodePtr &node) {
  constexpr size_t kXInputIndex = 0U;
  constexpr size_t kGammaInputIndex = 1U;
  constexpr size_t kBetaInputIndex = 2U;
  constexpr size_t kYOutputIndex = 0U;
  constexpr size_t kMeanOutputIndex = 1U;
  constexpr size_t kVarianceOutputIndex = 2U;

  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == 3U, node, "LayerNorm must have three inputs");
  LOWERING_WARN_RECORD_REASON(node->GetAllOutDataAnchorsSize() == 3U, node, "LayerNorm must have three outputs");
  const auto x_anchor = node->GetInDataAnchor(kXInputIndex);
  const auto gamma_anchor = node->GetInDataAnchor(kGammaInputIndex);
  const auto beta_anchor = node->GetInDataAnchor(kBetaInputIndex);
  const auto y_anchor = node->GetOutDataAnchor(kYOutputIndex);
  const auto mean_anchor = node->GetOutDataAnchor(kMeanOutputIndex);
  const auto variance_anchor = node->GetOutDataAnchor(kVarianceOutputIndex);
  GE_ASSERT_NOTNULL(x_anchor);
  GE_ASSERT_NOTNULL(gamma_anchor);
  GE_ASSERT_NOTNULL(beta_anchor);
  GE_ASSERT_NOTNULL(y_anchor);
  GE_ASSERT_NOTNULL(mean_anchor);
  GE_ASSERT_NOTNULL(variance_anchor);

  // 统计输出被图内节点或 NetOutput 使用时，不能以 ignored-output 占位替代其真实语义。
  LOWERING_WARN_RECORD_REASON(mean_anchor->GetPeerInDataNodesSize() == 0U, node, "LayerNorm mean output has consumers");
  LOWERING_WARN_RECORD_REASON(variance_anchor->GetPeerInDataNodesSize() == 0U, node,
                              "LayerNorm variance output has consumers");

  auto get_static_dims = [node](const auto &anchor, std::vector<Expression> &symbol_dims,
                                std::vector<int64_t> &static_dims) -> graphStatus {
    LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(anchor, symbol_dims) == GRAPH_SUCCESS, node,
                                "LayerNorm tensor has no symbolic shape");
    LOWERING_WARN_RECORD_REASON(!symbol_dims.empty(), node, "LayerNorm only supports rank greater than zero");
    static_dims.reserve(symbol_dims.size());
    for (const auto &dim : symbol_dims) {
      LOWERING_WARN_RECORD_REASON(dim.IsConstExpr(), node, "LayerNorm only supports static logical shape");
      int64_t value = 0;
      (void)dim.GetConstValue(value);
      LOWERING_WARN_RECORD_REASON(value > 0L, node, "LayerNorm dimension must be positive");
      static_dims.emplace_back(value);
    }
    return GRAPH_SUCCESS;
  };
  auto normalize_axis = [node](int64_t axis, size_t rank, const char *name, size_t &normalized) -> graphStatus {
    if (axis < 0L) {
      axis += static_cast<int64_t>(rank);
    }
    LOWERING_WARN_RECORD_REASON(axis >= 0L && axis < static_cast<int64_t>(rank), node,
                                "LayerNorm %s %ld is out of range for rank %zu", name, axis, rank);
    normalized = static_cast<size_t>(axis);
    return GRAPH_SUCCESS;
  };
  auto check_same_dims = [node](const std::vector<int64_t> &lhs, const std::vector<int64_t> &rhs,
                                const char *name) -> graphStatus {
    LOWERING_WARN_RECORD_REASON(lhs == rhs, node, "LayerNorm %s shape does not match", name);
    return GRAPH_SUCCESS;
  };

  std::vector<Expression> x_symbol_dims;
  std::vector<Expression> gamma_symbol_dims;
  std::vector<Expression> beta_symbol_dims;
  std::vector<Expression> y_symbol_dims;
  std::vector<Expression> mean_symbol_dims;
  std::vector<Expression> variance_symbol_dims;
  std::vector<int64_t> x_dims;
  std::vector<int64_t> gamma_dims;
  std::vector<int64_t> beta_dims;
  std::vector<int64_t> y_dims;
  std::vector<int64_t> mean_dims;
  std::vector<int64_t> variance_dims;
  GE_WARN_ASSERT(get_static_dims(x_anchor, x_symbol_dims, x_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(gamma_anchor, gamma_symbol_dims, gamma_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(beta_anchor, beta_symbol_dims, beta_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(y_anchor, y_symbol_dims, y_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(mean_anchor, mean_symbol_dims, mean_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(variance_anchor, variance_symbol_dims, variance_dims) == GRAPH_SUCCESS);

  auto op_desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op_desc);
  int64_t begin_norm_axis = 0;
  int64_t begin_params_axis = 0;
  float epsilon = 0.0F;
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetInt(op_desc, "begin_norm_axis", begin_norm_axis), node,
                              "Failed to get LayerNorm begin_norm_axis");
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetInt(op_desc, "begin_params_axis", begin_params_axis), node,
                              "Failed to get LayerNorm begin_params_axis");
  LOWERING_WARN_RECORD_REASON(
      AttrUtils::GetFloat(op_desc, "epsilon", epsilon) && std::isfinite(epsilon) && epsilon >= 0.0F, node,
      "LayerNorm epsilon must be finite and non-negative");

  size_t norm_axis = 0U;
  size_t params_axis = 0U;
  GE_WARN_ASSERT(normalize_axis(begin_norm_axis, x_dims.size(), "begin_norm_axis", norm_axis) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(normalize_axis(begin_params_axis, x_dims.size(), "begin_params_axis", params_axis) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(check_same_dims(x_dims, y_dims, "y") == GRAPH_SUCCESS);
  GE_WARN_ASSERT(check_same_dims(gamma_dims, beta_dims, "gamma/beta") == GRAPH_SUCCESS);

  std::vector<int64_t> expected_stat_dims = x_dims;
  std::fill(expected_stat_dims.begin() + norm_axis, expected_stat_dims.end(), 1L);
  GE_WARN_ASSERT(check_same_dims(mean_dims, expected_stat_dims, "mean") == GRAPH_SUCCESS);
  GE_WARN_ASSERT(check_same_dims(variance_dims, expected_stat_dims, "variance") == GRAPH_SUCCESS);

  // begin_params_axis 描述 gamma/beta 对齐到 x 的起点；每个参数维只能与 x 相等或为 1。
  LOWERING_WARN_RECORD_REASON(gamma_dims.size() == x_dims.size() - params_axis, node,
                              "LayerNorm gamma/beta rank does not match begin_params_axis");
  for (size_t i = 0U; i < gamma_dims.size(); ++i) {
    LOWERING_WARN_RECORD_REASON(gamma_dims[i] == 1L || gamma_dims[i] == x_dims[params_axis + i], node,
                                "LayerNorm gamma/beta shape cannot broadcast to x");
  }

  uint64_t reduce_count = 1U;
  for (size_t axis = norm_axis; axis < x_dims.size(); ++axis) {
    const auto dim = static_cast<uint64_t>(x_dims[axis]);
    LOWERING_WARN_RECORD_REASON(reduce_count <= std::numeric_limits<uint64_t>::max() / dim, node,
                                "LayerNorm reduce element count overflows");
    reduce_count *= dim;
  }

  auto x_src = x_anchor->GetPeerOutAnchor();
  auto gamma_src = gamma_anchor->GetPeerOutAnchor();
  auto beta_src = beta_anchor->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(x_src);
  GE_ASSERT_NOTNULL(gamma_src);
  GE_ASSERT_NOTNULL(beta_src);
  const auto x_desc = x_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(x_src->GetIdx());
  const auto gamma_desc = gamma_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(gamma_src->GetIdx());
  const auto beta_desc = beta_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(beta_src->GetIdx());
  const auto y_desc = op_desc->GetOutputDescPtr(kYOutputIndex);
  const auto mean_desc = op_desc->GetOutputDescPtr(kMeanOutputIndex);
  const auto variance_desc = op_desc->GetOutputDescPtr(kVarianceOutputIndex);
  GE_ASSERT_NOTNULL(x_desc);
  GE_ASSERT_NOTNULL(gamma_desc);
  GE_ASSERT_NOTNULL(beta_desc);
  GE_ASSERT_NOTNULL(y_desc);
  LOWERING_WARN_RECORD_REASON(IsNormDtype(x_desc->GetDataType()) && IsNormDtype(gamma_desc->GetDataType()) &&
                                  IsNormDtype(beta_desc->GetDataType()) && IsNormDtype(y_desc->GetDataType()) &&
                                  IsNormDtype(mean_desc->GetDataType()) && IsNormDtype(variance_desc->GetDataType()),
                              node, "LayerNorm dtype does not match GE OP Proto");

  auto x = loop::Load(x_anchor);
  if (x_desc->GetDataType() != DT_FLOAT) {
    x = loop::Cast(x, DT_FLOAT);
  }
  std::vector<int64_t> reduce_axes;
  reduce_axes.reserve(x_dims.size() - norm_axis);
  for (size_t axis = norm_axis; axis < x_dims.size(); ++axis) {
    if (x_dims[axis] != 1L) {
      reduce_axes.emplace_back(static_cast<int64_t>(axis));
    }
  }
  const auto rank = x_dims.size();
  const auto reduce_scale_bcast = ScalarBroadcast2Size(
      ToPrecString(static_cast<float>(1.0 / static_cast<double>(reduce_count)), 20), DT_FLOAT, rank);
  const auto epsilon_bcast = ScalarBroadcast2Size(ToPrecString(epsilon, 20), DT_FLOAT, rank);
  const auto rsqrt_exponent_bcast = ScalarBroadcast2Size("-0.5", DT_FLOAT, rank);
  // 通过现有 ReduceType 透传来源；生成 ASCIR 时仍为 Sum，仅额外携带 LayerNorm 来源标记。
  auto scaled_x = loop::Mul(x, reduce_scale_bcast);
  auto mean_bcast = reduce_axes.empty()
                        ? scaled_x
                        : loop::ReduceThenBroadcast(loop::ReduceType::LAYERNORM_SUM, scaled_x, reduce_axes);
  auto centered = loop::Sub(x, mean_bcast);
  auto square = loop::Mul(centered, centered);
  auto scaled_square = loop::Mul(square, reduce_scale_bcast);
  auto variance_bcast = reduce_axes.empty()
                            ? scaled_square
                            : loop::ReduceThenBroadcast(loop::ReduceType::LAYERNORM_SUM, scaled_square, reduce_axes);
  auto rstd = loop::Exp(loop::Mul(loop::Ln(loop::Add(variance_bcast, epsilon_bcast)), rsqrt_exponent_bcast));
  auto gamma = loop::Load(gamma_anchor);
  if (gamma_desc->GetDataType() != DT_FLOAT) {
    gamma = loop::Cast(gamma, DT_FLOAT);
  }
  gamma = loop::Broadcast(gamma, gamma_symbol_dims, x_symbol_dims);
  auto beta = loop::Load(beta_anchor);
  if (beta_desc->GetDataType() != DT_FLOAT) {
    beta = loop::Cast(beta, DT_FLOAT);
  }
  beta = loop::Broadcast(beta, beta_symbol_dims, x_symbol_dims);
  auto y = loop::Add(loop::Mul(loop::Mul(centered, rstd), gamma), beta);
  if (y_desc->GetDataType() != DT_FLOAT) {
    y = loop::Cast(y, y_desc->GetDataType());
  }
  (void)loop::Store(y_anchor, y);
  (void)loop::StoreIgnoredOutput(mean_anchor);
  (void)loop::StoreIgnoredOutput(variance_anchor);
  return GRAPH_SUCCESS;
}

graphStatus LowerConv2D(const NodePtr &node) {
  return InnerLowerConv2D(node, false);
}

graphStatus LowerExtendConv2D(const NodePtr &node) {
  return InnerLowerConv2D(node, true);
}

REGISTER_POINTWISE_LOWER(Abs, loop::Abs);
REGISTER_POINTWISE_LOWER(Add, loop::Add);
REGISTER_POINTWISE_LOWER(AddV2, loop::Add);
REGISTER_POINTWISE_LOWER(BitwiseAnd, loop::BitwiseAnd);
REGISTER_POINTWISE_LOWER(BitwiseNot, loop::BitwiseNot);
REGISTER_POINTWISE_LOWER(BitwiseOr, loop::BitwiseOr);
REGISTER_POINTWISE_LOWER(BitwiseXor, loop::BitwiseXor);
REGISTER_POINTWISE_LOWER(Ceil, loop::Ceil);
REGISTER_POINTWISE_LOWER(Cos, loop::Cos);
REGISTER_POINTWISE_LOWER(Cosh, loop::Cosh);
REGISTER_POINTWISE_LOWER(Div, loop::Div);
REGISTER_POINTWISE_LOWER(Equal, loop::Eq);
REGISTER_POINTWISE_LOWER(Erf, loop::Erf);
REGISTER_POINTWISE_LOWER(Erfc, loop::Erfc);
REGISTER_POINTWISE_LOWER(Exp, loop::Exp);
REGISTER_POINTWISE_LOWER(Expm1, loop::Expm1);
REGISTER_POINTWISE_LOWER(Floor, loop::Floor);
REGISTER_POINTWISE_LOWER(GreaterEqual, loop::Ge);
REGISTER_POINTWISE_LOWER(Greater, loop::Gt);
REGISTER_POINTWISE_LOWER(Invert, loop::BitwiseNot);
REGISTER_POINTWISE_LOWER(Less, loop::Lt);
REGISTER_POINTWISE_LOWER(IsNan, loop::IsNan);
REGISTER_POINTWISE_LOWER(IsFinite, loop::IsFinite);
REGISTER_POINTWISE_LOWER(LessEqual, loop::Le);
REGISTER_POINTWISE_LOWER(Lgamma, loop::Lgamma);
REGISTER_POINTWISE_LOWER(LogicalAnd, loop::LogicalAnd);
REGISTER_POINTWISE_LOWER(LogicalOr, loop::LogicalOr);
REGISTER_POINTWISE_LOWER(LogicalNot, loop::LogicalNot);
REGISTER_POINTWISE_LOWER(Maximum, loop::Maximum);
REGISTER_POINTWISE_LOWER(Minimum, loop::Minimum);
REGISTER_POINTWISE_LOWER(Mul, loop::Mul);
REGISTER_POINTWISE_LOWER(NotEqual, loop::Ne);
REGISTER_POINTWISE_LOWER(Neg, loop::Neg);
REGISTER_POINTWISE_LOWER(Pow, loop::Pow);
REGISTER_POINTWISE_LOWER(RealDiv, loop::TrueDiv);
REGISTER_POINTWISE_LOWER(Reciprocal, loop::Reciprocal);
REGISTER_POINTWISE_LOWER(Relu, loop::Relu);
REGISTER_POINTWISE_LOWER(Round, loop::Round);
REGISTER_POINTWISE_LOWER(Rsqrt, loop::Rsqrt);
REGISTER_POINTWISE_LOWER(Sigmoid, loop::Sigmoid);
REGISTER_POINTWISE_LOWER(Sign, loop::Sign);
REGISTER_POINTWISE_LOWER(Sin, loop::Sin);
REGISTER_POINTWISE_LOWER(Sinh, loop::Sinh);
REGISTER_POINTWISE_LOWER(Sqrt, loop::Sqrt);
REGISTER_POINTWISE_LOWER(Sub, loop::Sub);
REGISTER_POINTWISE_LOWER(Acos, loop::Acos);
REGISTER_POINTWISE_LOWER(Acosh, loop::Acosh);
REGISTER_POINTWISE_LOWER(Asin, loop::Asin);
REGISTER_POINTWISE_LOWER(Asinh, loop::Asinh);
REGISTER_POINTWISE_LOWER(Atan, loop::Atan);
REGISTER_POINTWISE_LOWER(Atanh, loop::Atanh);
REGISTER_POINTWISE_LOWER(Tan, loop::Tan);
REGISTER_POINTWISE_LOWER(Tanh, loop::Tanh);
REGISTER_POINTWISE_LOWER(SelectV2, loop::Where);
REGISTER_POINTWISE_LOWER(FloorDiv, loop::FloorDiv);
REGISTER_POINTWISE_LOWER(Gelu, loop::Gelu);

REGISTER_REDUCTION_LOWER(ReduceSum, loop::ReduceType::SUM);
REGISTER_REDUCTION_LOWER(ReduceSumD, loop::ReduceType::SUM);
REGISTER_REDUCTION_LOWER(ReduceMean, loop::ReduceType::MEAN);
REGISTER_REDUCTION_LOWER(ReduceMeanD, loop::ReduceType::MEAN);
REGISTER_REDUCTION_LOWER(ReduceMax, loop::ReduceType::MAX);
REGISTER_REDUCTION_LOWER(ReduceMaxD, loop::ReduceType::MAX);
REGISTER_REDUCTION_LOWER(ReduceMin, loop::ReduceType::MIN);
REGISTER_REDUCTION_LOWER(ReduceMinD, loop::ReduceType::MIN);
REGISTER_REDUCTION_LOWER(ReduceProd, loop::ReduceType::PROD);
REGISTER_REDUCTION_LOWER(ReduceProdD, loop::ReduceType::PROD);

REGISTER_LOWERING_WITH_EXISTED(Concat, LowerConcat);
REGISTER_LOWERING_WITH_EXISTED(ConcatD, LowerConcat);
REGISTER_LOWERING_WITH_EXISTED(ConcatV2, LowerConcat);
REGISTER_LOWERING_WITH_EXISTED(ConcatV2D, LowerConcat);

REGISTER_LOWERING_WITH_EXISTED(GatherV2, LowerGather);
REGISTER_LOWERING_WITH_EXISTED(Gather, LowerGather);

REGISTER_LOWERING_WITH_EXISTED(Tile, LowerTile);
REGISTER_LOWERING_WITH_EXISTED(TileD, LowerTile);

REGISTER_LOWERING_WITH_EXISTED(Slice, LowerSlice);
REGISTER_LOWERING_WITH_EXISTED(SliceD, LowerSlice);
REGISTER_LOWERING_WITH_EXISTED(StridedSlice, LowerStridedSlice);
REGISTER_LOWERING_WITH_EXISTED(StridedSliceD, LowerStridedSlice);
REGISTER_LOWERING_WITH_EXISTED(StridedSliceV2, LowerStridedSlice);
REGISTER_LOWERING_WITH_EXISTED(StridedSliceV3, LowerStridedSliceV3);
REGISTER_LOWERING_WITH_EXISTED(Split, LowerSplit);
REGISTER_LOWERING_WITH_EXISTED(SplitD, LowerSplit);
REGISTER_LOWERING_WITH_EXISTED(SplitV, LowerSplit);
REGISTER_LOWERING_WITH_EXISTED(SplitVD, LowerSplit);
REGISTER_LOWERING_WITH_EXISTED(Transpose, LowerTranspose);
REGISTER_LOWERING_WITH_EXISTED(TransposeD, LowerTranspose);

REGISTER_LOWERING_WITH_EXISTED(MatMul, LowerMatMul);
REGISTER_LOWERING_WITH_EXISTED(MatMulV2, LowerMatMul);
REGISTER_LOWERING_WITH_EXISTED(MatMulV3, LowerMatMul);
REGISTER_LOWERING_WITH_EXISTED(BatchMatMul, BatchLowerMatMul);
REGISTER_LOWERING_WITH_EXISTED(BatchMatMulV2, BatchLowerMatMul);
REGISTER_LOWERING_WITH_EXISTED(BatchMatMulV3, BatchLowerMatMul);

REGISTER_LOWERING_WITH_EXISTED(Conv2D, LowerConv2D);
REGISTER_LOWERING_WITH_EXISTED(Conv2DV2, LowerConv2D);
// ExtendConv2D 走同一套 InnerLowerConv2D，通过 is_extend_conv2d 切换 ASCIR 变体。
REGISTER_LOWERING_WITH_EXISTED(ExtendConv2D, LowerExtendConv2D);

REGISTER_LOWERING_WITH_EXISTED(LayerNorm, LowerLayerNorm);
REGISTER_LOWERING_WITH_EXISTED(LayerNormV3, LowerLayerNorm);
REGISTER_LOWERING_WITH_EXISTED(RmsNorm, LowerRmsNorm);
REGISTER_LOWERING_WITH_EXISTED(BatchNorm, LowerBatchNorm);
REGISTER_LOWERING_WITH_EXISTED(BNTrainingUpdateV3, LowerBNTrainingUpdateV3);

REGISTER_LOWERING_WITH_EXISTED(SoftmaxV2, LowerSoftmaxV2);
REGISTER_LOWERING_WITH_EXISTED(LogSoftmaxV2, LowerLogSoftmax);

REGISTER_LOWERING(ClipByValue) {
  loop::Index broadcasted;
  std::vector<loop::Index> indices;

  auto x = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(x);
  auto y = node->GetInDataAnchor(1);
  GE_ASSERT_NOTNULL(y);
  auto z = node->GetInDataAnchor(2);
  GE_ASSERT_NOTNULL(z);

  auto input_tensor = x->GetPeerOutAnchor();
  auto clip_value_min = y->GetPeerOutAnchor();
  auto clip_value_max = z->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(input_tensor);
  GE_ASSERT_NOTNULL(clip_value_min);
  GE_ASSERT_NOTNULL(clip_value_max);
  std::vector<Expression> input_tensor_dims;
  std::vector<Expression> clip_value_min_dims;
  std::vector<Expression> clip_value_max_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input_tensor, input_tensor_dims) == GRAPH_SUCCESS, node,
                              "Failed to get input_tensor symbol shape.");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(clip_value_min, clip_value_min_dims) == GRAPH_SUCCESS, node,
                              "Failed to get clip_value_min shape.");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(clip_value_max, clip_value_max_dims) == GRAPH_SUCCESS, node,
                              "Failed to get clip_value_max shape.");

  auto UnsqueezeToMatchRank = [&](loop::LoopVar tensor, std::vector<Expression> &dims) {
    if (dims.size() < input_tensor_dims.size()) {
      const size_t num_unsqueeze = input_tensor_dims.size() - dims.size();
      for (size_t i = 0U; i < num_unsqueeze; i++) {
        tensor = loop::Unsqueeze(tensor, static_cast<int64_t>(i));
        dims.emplace(dims.begin(), Symbol(1));
      }
    }
    return tensor;
  };

  auto clip_value_min_tensor = UnsqueezeToMatchRank(loop::Load(y), clip_value_min_dims);
  auto clip_value_max_tensor = UnsqueezeToMatchRank(loop::Load(z), clip_value_max_dims);

  indices.emplace_back(input_tensor_dims);
  indices.emplace_back(clip_value_min_dims);
  indices.emplace_back(clip_value_max_dims);

  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcasted) == GRAPH_SUCCESS, node, "Failed to apply broadcast.");
  constexpr size_t clip_value_min_idx = 1U;
  constexpr size_t clip_value_max_idx = 2U;
  auto clip_value_min_var = loop::Broadcast(clip_value_min_tensor, indices[clip_value_min_idx], broadcasted);
  auto clip_value_max_var = loop::Broadcast(clip_value_max_tensor, indices[clip_value_max_idx], broadcasted);

  auto minimum = loop::Minimum(loop::Load(x), clip_value_max_var);
  (void)loop::Store(node->GetOutDataAnchor(0), loop::Maximum(minimum, clip_value_min_var));
  return GRAPH_SUCCESS;
}

// ClipByValueV2 与 ClipByValue 输入布局一致（x/clip_value_min/clip_value_max 三路广播），复用同一 lowering
REGISTER_LOWERING_WITH_EXISTED(ClipByValueV2, LoweringClipByValue);

// FloorMod 映射 ascir Remainder：RemainderExtend 语义为 dividend - floor(dividend/divisor)*divisor，
// 即 floor 语义模（结果符号与除数一致），与 GE FloorMod 精确一致；后端注册 dtype 为 FLOAT/INT32
// （int32 经 Cast 转 float 计算，|值|>2^24 精度损失为后端既有文档化边界），其余 dtype（fp16/int64）
// 由 ascir dtype 门控在 kernel box 推断期拒绝并按既有链路回退，无正确性风险。
REGISTER_POINTWISE_LOWER(FloorMod, loop::Remainder);

REGISTER_LOWERING(BiasAdd) {
  std::vector<Expression> dims;
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node, "Failed to get 0th-input shape.");
  std::string data_format;
  GE_ASSERT(AttrUtils::GetStr(node->GetOpDesc(), "data_format", data_format));

  int32_t offset = -1;
  if (data_format == "NHWC") {
    offset = dims.size() - 1;
  } else if (data_format == "NCHW") {
    offset = dims.size() - 3;
  } else {
    GELOGI("BiasAdd node %s does not support data format %s; expected NHWC or NCHW.", node->GetNamePtr(),
           data_format.c_str());
    return GRAPH_FAILED;
  }

  std::vector<loop::BroadcastOp::DimKind> status;
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status[offset] = loop::BroadcastOp::DimKind::NORMAL;
  std::vector<loop::LoopVar> vars = {loop::Load(node->GetInDataAnchor(0)),
                                     loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), status)};
  auto out_anchor = node->GetOutDataAnchor(0);
  GE_ASSERT_NOTNULL(out_anchor);
  (void)loop::Store(out_anchor, loop::Add(vars));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(ZerosLike) {
  LOWERING_WARN_RECORD_REASON(node->GetOutNodesSize() == 1U, node, "Node single out anchor has multi-reference");
  auto after_node = node->GetOutNodes().at(0);
  GE_ASSERT_NOTNULL(after_node);
  LOWERING_WARN_RECORD_REASON(
      find(reduce_types.begin(), reduce_types.end(), after_node->GetType()) == reduce_types.end(), node,
      "After node is reduce type, fusing them is meaningless");
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  GE_ASSERT_NOTNULL(src->GetOwnerNode());
  GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  auto dtype = desc->GetDataType();
  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node, "Failed to get input shape.");

  loop::LoopVar scalar_var = loop::Scalar("0", dtype);
  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  (void)loop::Store(node->GetOutDataAnchor(0), loop::Broadcast(scalar_var, status));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(SigmoidGrad) {
  auto x = node->GetInDataAnchor(0);
  GE_ASSERT_NOTNULL(x);
  auto y = node->GetInDataAnchor(1);
  GE_ASSERT_NOTNULL(y);
  auto src = x->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  GE_ASSERT_NOTNULL(src->GetOwnerNode());
  GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  auto dtype = desc->GetDataType();
  auto sub_x = loop::Sub(loop::Scalar("1", dtype), loop::Load(x));
  auto mul_x = loop::Mul(loop::Load(x), sub_x);
  (void)loop::Store(node->GetOutDataAnchor(0), loop::Mul(mul_x, loop::Load(y)));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Fill) {
  auto after_node = node->GetOutNodes().at(0);
  GE_ASSERT_NOTNULL(after_node);
  LOWERING_WARN_RECORD_REASON(
      find(reduce_types.begin(), reduce_types.end(), after_node->GetType()) == reduce_types.end(), node,
      "After node is reduce type, fusing them is meaningless");
  std::vector<loop::Index> indices;
  std::vector<Expression> src_dims;
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(1));
  auto src = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, src_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 1-input shape.");
  indices.emplace_back(src_dims);

  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), dims) == GRAPH_SUCCESS, node,
                              "Failed to get output shape.");
  indices.emplace_back(dims);
  loop::Index broadcast;
  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcast) == GRAPH_SUCCESS, node, "Failed to do broadcast.");
  (void)loop::Store(node->GetOutDataAnchor(0),
                    loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), src_dims, broadcast));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(AddN) {
  loop::Index broadcasted;
  std::vector<loop::Index> indices;
  for (auto &in_anchor : node->GetAllInDataAnchors()) {
    auto src = in_anchor->GetPeerOutAnchor();
    LOWERING_WARN_RECORD_REASON(src != nullptr, node, "Input anchor is nullptr");
    auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
    GE_ASSERT_NOTNULL(desc);
    auto sym_attr = desc->GetAttrsGroup<SymbolicDescAttr>();
    LOWERING_WARN_RECORD_REASON(sym_attr != nullptr, node, "No symbolic desc attr.");
    indices.emplace_back(AutofuseUtils::GetSymbolDims(sym_attr->symbolic_tensor.GetOriginSymbolShape()));
  }
  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcasted) == GRAPH_SUCCESS, node,
                              "Failed to apply input broadcast");

  auto sum = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), indices[0], broadcasted);
  for (size_t i = 1U; i < node->GetAllInDataAnchorsSize(); i++) {
    sum = loop::Add(
        sum, loop::Broadcast(loop::Load(node->GetInDataAnchor(static_cast<int32_t>(i))), indices[i], broadcasted));
  }
  loop::Store(node->GetOutDataAnchor(0), sum);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Square) {
  auto x = loop::Load(node->GetInDataAnchor(0));
  loop::Store(node->GetOutDataAnchor(0), loop::Mul(x, x));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Swish) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);

  float scale = 1.0f;
  (void)AttrUtils::GetFloat(node->GetOpDesc(), "scale", scale);
  auto x = loop::Load(node->GetInDataAnchor(0));
  auto sigmoid_input = x;
  if (!IsClose(scale, 1.0f)) {
    GE_ASSERT_NOTNULL(src->GetOwnerNode());
    GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
    auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
    GE_ASSERT_NOTNULL(desc);
    std::vector<Expression> dims;
    LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                                "Failed to get 0th-input symbol shape.");
    auto scalar_scale = ScalarBroadcast2Size(ToPrecString(scale, 7), desc->GetDataType(), dims.size());
    sigmoid_input = loop::Mul(x, scalar_scale);
  }
  loop::Store(node->GetOutDataAnchor(0), loop::Mul(x, loop::Sigmoid(sigmoid_input)));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(SquaredDifference) {
  auto kernel = [](const std::vector<loop::LoopVar> &vars) -> loop::LoopVar {
    auto sub = loop::Sub(vars[0], vars[1]);
    return loop::Mul(sub, sub);
  };
  return LowerPointwise(node, kernel);
}

REGISTER_LOWERING(Cast) {
  auto x = loop::Load(node->GetInDataAnchor(0));
  int32_t data_type = 0;
  GE_ASSERT_TRUE(ge::AttrUtils::GetInt(node->GetOpDesc(), "dst_type", data_type));
  LOWERING_WARN_RECORD_REASON(static_cast<ge::DataType>(data_type) != ge::DT_BOOL, node,
                              "Dst type does not support bool.");
  bool auto_inserted = false;
  (void)AttrUtils::GetBool(node->GetOpDesc(), kAutoFuseInsertedCastAttr, auto_inserted);
  auto result = loop::Cast(x, static_cast<ge::DataType>(data_type), auto_inserted);
  loop::Store(node->GetOutDataAnchor(0), result);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(BiasAddGrad) {
  std::vector<Expression> dims;
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node, "Failed to get 0th-input shape.");
  std::string data_format;
  GE_ASSERT(AttrUtils::GetStr(node->GetOpDesc(), "data_format", data_format));
  size_t offset = 0U;
  if (data_format == "NCHW") {
    GE_ASSERT(dims.size() >= 3U);
    offset = dims.size() - 3U;
  } else if (data_format == "NHWC") {
    GE_ASSERT(!dims.empty());
    offset = dims.size() - 1U;
  } else {
    GELOGI("BiasAddGrad node %s does not support data format %s; expected NHWC or NCHW.", node->GetNamePtr(),
           data_format.c_str());
    return GRAPH_FAILED;
  }
  std::vector<size_t> reduced_axis;
  for (size_t i = 0U; i < dims.size(); i++) {
    if (i != offset) {
      reduced_axis.emplace_back(i);
    }
  }
  auto x = loop::Load(node->GetInDataAnchor(0));
  loop::StoreReduction(loop::ReduceType::SUM, node->GetOutDataAnchor(0), x, dims, reduced_axis);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(BroadcastTo) {
  std::vector<loop::Index> indices;
  const auto x_anchor = node->GetInDataAnchor(0);
  const auto shape_anchor = node->GetInDataAnchor(1);
  GE_ASSERT_NOTNULL(x_anchor);
  GE_ASSERT_NOTNULL(shape_anchor);
  auto x = loop::Load(x_anchor);
  auto shape = loop::Load(shape_anchor);
  std::vector<ge::Expression> x_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetInDataAnchor(0), x_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0-th input symbol shape.");

  std::vector<Expression> output_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), output_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0-th output symbol shape.");
  indices.emplace_back(output_dims);
  indices.emplace_back(x_dims);

  loop::Index broadcast;
  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcast) == GRAPH_SUCCESS, node, "Failed to apply input broadcast");
  loop::Store(node->GetOutDataAnchor(0), loop::Broadcast(x, x_dims, broadcast));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(AddLayerNorm) {
  constexpr size_t kX1InputIndex = 0U;
  constexpr size_t kX2InputIndex = 1U;
  constexpr size_t kGammaInputIndex = 2U;
  constexpr size_t kBetaInputIndex = 3U;
  constexpr size_t kBiasInputIndex = 4U;
  constexpr size_t kYOutputIndex = 0U;
  constexpr size_t kMeanOutputIndex = 1U;
  constexpr size_t kRstdOutputIndex = 2U;
  constexpr size_t kXOutputIndex = 3U;

  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == 5U, node, "AddLayerNorm must have five inputs");
  LOWERING_WARN_RECORD_REASON(node->GetAllOutDataAnchorsSize() == 4U, node, "AddLayerNorm must have four outputs");
  const auto x1_anchor = node->GetInDataAnchor(kX1InputIndex);
  const auto x2_anchor = node->GetInDataAnchor(kX2InputIndex);
  const auto gamma_anchor = node->GetInDataAnchor(kGammaInputIndex);
  const auto beta_anchor = node->GetInDataAnchor(kBetaInputIndex);
  const auto bias_anchor = node->GetInDataAnchor(kBiasInputIndex);
  const auto y_anchor = node->GetOutDataAnchor(kYOutputIndex);
  const auto mean_anchor = node->GetOutDataAnchor(kMeanOutputIndex);
  const auto rstd_anchor = node->GetOutDataAnchor(kRstdOutputIndex);
  const auto x_anchor = node->GetOutDataAnchor(kXOutputIndex);

  // mean、rstd 和 x 无法由 ignored-output 代替真实数据输出时，整节点保持原路径。
  LOWERING_WARN_RECORD_REASON(mean_anchor->GetPeerInDataNodesSize() == 0U, node,
                              "AddLayerNorm mean output has consumers");
  LOWERING_WARN_RECORD_REASON(rstd_anchor->GetPeerInDataNodesSize() == 0U, node,
                              "AddLayerNorm rstd output has consumers");
  LOWERING_WARN_RECORD_REASON(x_anchor->GetPeerInDataNodesSize() == 0U, node, "AddLayerNorm x output has consumers");

  auto get_static_dims = [node](const auto &anchor, std::vector<Expression> &symbol_dims,
                                std::vector<int64_t> &static_dims) -> graphStatus {
    LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(anchor, symbol_dims) == GRAPH_SUCCESS, node,
                                "AddLayerNorm tensor has no symbolic shape");
    LOWERING_WARN_RECORD_REASON(!symbol_dims.empty(), node, "AddLayerNorm only supports rank greater than zero");
    static_dims.reserve(symbol_dims.size());
    for (const auto &dim : symbol_dims) {
      LOWERING_WARN_RECORD_REASON(dim.IsConstExpr(), node, "AddLayerNorm only supports static logical shape");
      int64_t value = 0;
      (void)dim.GetConstValue(value);
      LOWERING_WARN_RECORD_REASON(value > 0L, node, "AddLayerNorm dimension must be positive");
      static_dims.emplace_back(value);
    }
    return GRAPH_SUCCESS;
  };
  auto check_same_dims = [node](const std::vector<int64_t> &lhs, const std::vector<int64_t> &rhs,
                                const char *name) -> graphStatus {
    LOWERING_WARN_RECORD_REASON(lhs == rhs, node, "AddLayerNorm %s shape does not match", name);
    return GRAPH_SUCCESS;
  };

  std::vector<Expression> x1_symbol_dims;
  std::vector<Expression> x2_symbol_dims;
  std::vector<Expression> gamma_symbol_dims;
  std::vector<Expression> beta_symbol_dims;
  std::vector<Expression> bias_symbol_dims;
  std::vector<Expression> y_symbol_dims;
  std::vector<Expression> mean_symbol_dims;
  std::vector<Expression> rstd_symbol_dims;
  std::vector<Expression> x_symbol_dims;
  std::vector<int64_t> x1_dims;
  std::vector<int64_t> x2_dims;
  std::vector<int64_t> gamma_dims;
  std::vector<int64_t> beta_dims;
  std::vector<int64_t> bias_dims;
  std::vector<int64_t> y_dims;
  std::vector<int64_t> mean_dims;
  std::vector<int64_t> rstd_dims;
  std::vector<int64_t> x_dims;
  GE_WARN_ASSERT(get_static_dims(x1_anchor, x1_symbol_dims, x1_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(x2_anchor, x2_symbol_dims, x2_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(gamma_anchor, gamma_symbol_dims, gamma_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(beta_anchor, beta_symbol_dims, beta_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(y_anchor, y_symbol_dims, y_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(mean_anchor, mean_symbol_dims, mean_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(rstd_anchor, rstd_symbol_dims, rstd_dims) == GRAPH_SUCCESS);
  GE_WARN_ASSERT(get_static_dims(x_anchor, x_symbol_dims, x_dims) == GRAPH_SUCCESS);

  const auto bias_src = bias_anchor->GetPeerOutAnchor();
  const bool has_bias = bias_src != nullptr;
  if (has_bias) {
    GE_WARN_ASSERT(get_static_dims(bias_anchor, bias_symbol_dims, bias_dims) == GRAPH_SUCCESS);
  }
  GE_WARN_ASSERT(check_same_dims(x1_dims, x2_dims, "x2") == GRAPH_SUCCESS);
  GE_WARN_ASSERT(check_same_dims(x1_dims, y_dims, "y") == GRAPH_SUCCESS);
  GE_WARN_ASSERT(check_same_dims(x1_dims, x_dims, "x") == GRAPH_SUCCESS);
  GE_WARN_ASSERT(check_same_dims(gamma_dims, beta_dims, "gamma/beta") == GRAPH_SUCCESS);
  LOWERING_WARN_RECORD_REASON(gamma_dims.size() <= x1_dims.size(), node,
                              "AddLayerNorm gamma/beta rank cannot exceed x1 rank");
  const auto norm_axis = x1_dims.size() - gamma_dims.size();
  for (size_t i = 0U; i < gamma_dims.size(); ++i) {
    LOWERING_WARN_RECORD_REASON(gamma_dims[i] == x1_dims[norm_axis + i], node,
                                "AddLayerNorm gamma/beta must match x1's trailing norm dimensions");
  }

  std::vector<int64_t> expected_stat_dims = x1_dims;
  for (size_t i = norm_axis; i < expected_stat_dims.size(); ++i) {
    expected_stat_dims[i] = 1L;
  }
  GE_WARN_ASSERT(check_same_dims(mean_dims, expected_stat_dims, "mean") == GRAPH_SUCCESS);
  GE_WARN_ASSERT(check_same_dims(rstd_dims, expected_stat_dims, "rstd") == GRAPH_SUCCESS);
  if (has_bias) {
    LOWERING_WARN_RECORD_REASON(bias_dims.size() <= x1_dims.size(), node,
                                "AddLayerNorm bias rank cannot exceed x1 rank");
    const auto offset = x1_dims.size() - bias_dims.size();
    for (size_t i = 0U; i < bias_dims.size(); ++i) {
      LOWERING_WARN_RECORD_REASON(bias_dims[i] == 1L || bias_dims[i] == x1_dims[offset + i], node,
                                  "AddLayerNorm bias cannot broadcast to x1");
    }
  }

  const auto op_desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op_desc);
  float epsilon = 0.0F;
  bool additional_output = false;
  LOWERING_WARN_RECORD_REASON(
      AttrUtils::GetFloat(op_desc, "epsilon", epsilon) && std::isfinite(epsilon) && epsilon >= 0.0F, node,
      "AddLayerNorm epsilon must be finite and non-negative");
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetBool(op_desc, "additional_output", additional_output) && !additional_output,
                              node, "AddLayerNorm additional_output is not supported");

  const auto x1_src = x1_anchor->GetPeerOutAnchor();
  const auto x2_src = x2_anchor->GetPeerOutAnchor();
  const auto gamma_src = gamma_anchor->GetPeerOutAnchor();
  const auto beta_src = beta_anchor->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(x1_src);
  GE_ASSERT_NOTNULL(x2_src);
  GE_ASSERT_NOTNULL(gamma_src);
  GE_ASSERT_NOTNULL(beta_src);
  const auto x1_desc = x1_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(x1_src->GetIdx());
  const auto x2_desc = x2_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(x2_src->GetIdx());
  const auto gamma_desc = gamma_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(gamma_src->GetIdx());
  const auto beta_desc = beta_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(beta_src->GetIdx());
  const auto y_desc = op_desc->GetOutputDescPtr(kYOutputIndex);
  const auto mean_desc = op_desc->GetOutputDescPtr(kMeanOutputIndex);
  const auto rstd_desc = op_desc->GetOutputDescPtr(kRstdOutputIndex);
  const auto x_desc = op_desc->GetOutputDescPtr(kXOutputIndex);
  GE_ASSERT_NOTNULL(x1_desc);
  GE_ASSERT_NOTNULL(x2_desc);
  GE_ASSERT_NOTNULL(gamma_desc);
  GE_ASSERT_NOTNULL(beta_desc);
  GE_ASSERT_NOTNULL(y_desc);
  GE_ASSERT_NOTNULL(mean_desc);
  GE_ASSERT_NOTNULL(rstd_desc);
  GE_ASSERT_NOTNULL(x_desc);
  LOWERING_WARN_RECORD_REASON(IsNormDtype(x1_desc->GetDataType()) && IsNormDtype(x2_desc->GetDataType()) &&
                                  IsNormDtype(gamma_desc->GetDataType()) && IsNormDtype(beta_desc->GetDataType()) &&
                                  IsNormDtype(y_desc->GetDataType()) && IsNormDtype(x_desc->GetDataType()) &&
                                  mean_desc->GetDataType() == DT_FLOAT && rstd_desc->GetDataType() == DT_FLOAT,
                              node, "AddLayerNorm dtype does not match GE OP Proto");
  if (has_bias) {
    const auto bias_desc = bias_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(bias_src->GetIdx());
    GE_ASSERT_NOTNULL(bias_desc);
    LOWERING_WARN_RECORD_REASON(IsNormDtype(bias_desc->GetDataType()), node, "AddLayerNorm bias dtype is unsupported");
  }

  auto x1 = loop::Load(x1_anchor);
  if (x1_desc->GetDataType() != DT_FLOAT) {
    x1 = loop::Cast(x1, DT_FLOAT);
  }
  auto x2 = loop::Load(x2_anchor);
  if (x2_desc->GetDataType() != DT_FLOAT) {
    x2 = loop::Cast(x2, DT_FLOAT);
  }
  auto gamma = loop::Load(gamma_anchor);
  if (gamma_desc->GetDataType() != DT_FLOAT) {
    gamma = loop::Cast(gamma, DT_FLOAT);
  }
  auto beta = loop::Load(beta_anchor);
  if (beta_desc->GetDataType() != DT_FLOAT) {
    beta = loop::Cast(beta, DT_FLOAT);
  }
  auto z = loop::Add(x1, x2);
  if (has_bias) {
    auto bias = loop::Load(bias_anchor);
    const auto bias_desc = bias_src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(bias_src->GetIdx());
    if (bias_desc->GetDataType() != DT_FLOAT) {
      bias = loop::Cast(bias, DT_FLOAT);
    }
    z = loop::Add(z, loop::Broadcast(bias, bias_symbol_dims, x1_symbol_dims));
  }
  std::vector<int64_t> reduce_axes;
  for (size_t i = norm_axis; i < x1_dims.size(); ++i) {
    if (x1_dims[i] != 1L) {
      reduce_axes.emplace_back(static_cast<int64_t>(i));
    }
  }
  auto mean_bcast = reduce_axes.empty() ? z : loop::ReduceThenBroadcast(loop::ReduceType::MEAN, z, reduce_axes);
  auto centered = loop::Sub(z, mean_bcast);
  auto square = loop::Mul(centered, centered);
  auto variance_bcast =
      reduce_axes.empty() ? square : loop::ReduceThenBroadcast(loop::ReduceType::MEAN, square, reduce_axes);
  const auto epsilon_bcast = ScalarBroadcast2Size(ToPrecString(epsilon, 20), DT_FLOAT, x1_dims.size());
  auto rstd = loop::Rsqrt(loop::Add(variance_bcast, epsilon_bcast));
  gamma = loop::Broadcast(gamma, gamma_symbol_dims, x1_symbol_dims);
  beta = loop::Broadcast(beta, beta_symbol_dims, x1_symbol_dims);
  auto y = loop::Add(loop::Mul(loop::Mul(centered, rstd), gamma), beta);
  if (y_desc->GetDataType() != DT_FLOAT) {
    y = loop::Cast(y, y_desc->GetDataType());
  }
  (void)loop::Store(y_anchor, y);
  (void)loop::StoreIgnoredOutput(mean_anchor);
  (void)loop::StoreIgnoredOutput(rstd_anchor);
  (void)loop::StoreIgnoredOutput(x_anchor);
  return GRAPH_SUCCESS;
}
REGISTER_LOWERING(LayerNormBetaGammaBackpropV2) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(1));
  auto dy = loop::Load(node->GetInDataAnchor(0));
  auto res_for_gamma = loop::Load(node->GetInDataAnchor(1));
  auto mul = loop::Mul(dy, res_for_gamma);
  std::vector<loop::Index> indices;
  std::vector<ge::Expression> dy_dims;
  std::vector<ge::Expression> res_for_gamma_dims;
  auto src_dy = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src_dy);
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src_dy, dy_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  auto src_res_for_gamma = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src_res_for_gamma);
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src_res_for_gamma, res_for_gamma_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 1st-input symbol shape.");
  indices.emplace_back(dy_dims);
  indices.emplace_back(res_for_gamma_dims);
  loop::Index mul_shape;
  Broadcast(indices, mul_shape);

  // dy_shape compare with output_shape for get the reduce_axis. dy_shape [s0, s1, s2]  output_shape[s0, s1]
  // reduce_axis[2]
  std::vector<size_t> reduce_axis;
  std::vector<Expression> output_dims;
  vector<int64_t> shape_gamma;
  AttrUtils::GetListInt(node->GetOpDesc(), "shape_gamma", shape_gamma);
  auto it = find(shape_gamma.begin(), shape_gamma.end(), -1);
  if (it == shape_gamma.end()) {
    for (size_t i = 0; i < shape_gamma.size(); i++) {
      reduce_axis.emplace_back(i);
    }
  } else {
    for (size_t i = 0; i < shape_gamma.size(); i++) {
      if (shape_gamma[i] == -1) {
        reduce_axis.emplace_back(i);
      }
    }
  }

  auto pd_gamma = loop::StoreReduction(loop::ReduceType::SUM, node->GetOutDataAnchor(0), mul, mul_shape, reduce_axis);
  auto pd_beta = loop::StoreReduction(loop::ReduceType::SUM, node->GetOutDataAnchor(1), dy, dy_dims, reduce_axis);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(ReluGrad) {
  auto gradients = loop::Load(node->GetInDataAnchor(0));
  auto features = loop::Load(node->GetInDataAnchor(1));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  LOWERING_WARN_RECORD_REASON(
      (src != nullptr) && (src->GetOwnerNode() != nullptr) && (src->GetOwnerNode()->GetOpDesc() != nullptr), node,
      "0th-input is null");
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  GE_ASSERT_NOTNULL(desc);
  auto dtype = desc->GetDataType();
  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  auto zero = loop::Broadcast(loop::Scalar("0", dtype), status);
  DataType transdtype = dtype;

  if ((dtype == DT_INT8) || (dtype == DT_UINT8)) {
    features = loop::Cast(features, DT_FLOAT16);
    transdtype = DT_FLOAT16;
  }
  if (dtype == DT_BF16) {
    features = loop::Cast(features, DT_FLOAT);
    transdtype = DT_FLOAT;
  }

  if ((transdtype != DT_FLOAT) && (transdtype != DT_FLOAT16) && (transdtype != DT_INT32)) {
    loop::Store(node->GetOutDataAnchor(0), loop::Where(loop::Le(features, zero), zero, gradients));
    return GRAPH_SUCCESS;
  }

  auto derivative = CalculateOneOrZero(features, transdtype, status);
  LOWERING_WARN_RECORD_REASON(derivative.IsValid(), node, "derivative is invalid.");
  if ((dtype == DT_INT8) || (dtype == DT_UINT8) || (dtype == DT_BF16)) {
    derivative = loop::Cast(derivative, dtype);
  }

  loop::Store(node->GetOutDataAnchor(0), loop::Mul(gradients, derivative));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(RsqrtGrad) {
  auto y = loop::Load(node->GetInDataAnchor(0));
  auto dy = loop::Load(node->GetInDataAnchor(1));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  GE_ASSERT_NOTNULL(src);
  GE_ASSERT_NOTNULL(src->GetOwnerNode());
  GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  LOWERING_WARN_RECORD_REASON(desc != nullptr, node, "Input opdesc is nullptr.");
  auto dtype = desc->GetDataType();

  auto scalar_num = loop::Scalar("-0.5", dtype);
  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  scalar_num = loop::Broadcast(scalar_num, status);
  auto z = loop::Mul(scalar_num, loop::Mul(dy, loop::Mul(y, loop::Mul(y, y))));
  loop::Store(node->GetOutDataAnchor(0), z);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Muls) {
  auto x = loop::Load(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  LOWERING_WARN_RECORD_REASON(desc != nullptr, node, "Input opdesc is nullptr.");
  auto dtype = desc->GetDataType();

  float32_t value = 0;
  GE_WARN_ASSERT(AttrUtils::GetFloat(node->GetOpDesc(), "value", value), "Failed to get value from opdesc.");

  std::ostringstream oss;
  oss.precision(7);            // 设置小数点后位数
  oss << std::fixed << value;  // 固定小数格式
  std::string slope_str = oss.str();
  auto scalar_value = loop::Scalar(slope_str, dtype);
  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  scalar_value = loop::Broadcast(scalar_value, status);

  loop::Store(node->GetOutDataAnchor(0), loop::Mul(x, scalar_value));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(SquareSumV1) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto x_anchor = loop::Load(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  std::vector<int64_t> axis;
  GE_ASSERT(AttrUtils::GetListInt(node->GetOpDesc(), "axis", axis));

  auto pow = loop::Mul(x_anchor, x_anchor);
  std::vector<ge::Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node, "Failed to get input shape.");
  int32_t dim_num = dims.size();
  std::vector<size_t> reduce_axis;

  for (size_t i = 0; i < axis.size(); i++) {
    int64_t dim = axis[i] < 0 ? static_cast<int64_t>(dim_num) + axis[i] : axis[i];
    reduce_axis.emplace_back(static_cast<size_t>(dim));
  }

  loop::StoreReduction(loop::ReduceType::SUM, node->GetOutDataAnchor(0), pow, dims, reduce_axis);
  return GRAPH_SUCCESS;
}

// UnsqueezeV3/SqueezeV3 的 axes 是第 2 个（可选）输入，需从常量数据解析；输入未连接时
// 返回空 axes（SqueezeV3 语义为压掉所有长度为 1 的轴），由 Lower*WithAxes 继续处理。
graphStatus GetAxesFromOptionalConstInput(const NodePtr &node, std::vector<int64_t> &axes) {
  const auto axes_anchor = node->GetInDataAnchor(1);
  if ((axes_anchor == nullptr) || (axes_anchor->GetPeerOutAnchor() == nullptr)) {
    GELOGI("node %s(%s) axes input[1] is optional without feed, treat as empty axes.", node->GetNamePtr(),
           node->GetTypePtr());
    return GRAPH_SUCCESS;
  }
  const auto op_desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op_desc);
  const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
  ge::Tensor axes_tensor;
  LOWERING_WARN_RECORD_REASON(
      op.GetInputConstData(op_desc->GetInputNameByIndex(1U).c_str(), axes_tensor) == ge::SUCCESS, node,
      "Failed to get axes const input data, input is dynamic axes");
  const std::vector<int64_t> dims = axes_tensor.GetTensorDesc().GetShape().GetDims();
  LOWERING_WARN_RECORD_REASON(dims.size() <= 1U, node, "axes must be a scalar or vector");
  LOWERING_WARN_RECORD_REASON(axes_tensor.GetData() != nullptr, node, "axes tensor is null");
  const int64_t num_axes = dims.empty() ? 1 : dims[0];
  LOWERING_WARN_RECORD_REASON(num_axes >= 0, node, "axes num must be positive");
  const ge::DataType tensor_dtype = axes_tensor.GetTensorDesc().GetDataType();
  for (int64_t i = 0; i < num_axes; ++i) {
    if (tensor_dtype == ge::DT_INT32) {
      axes.emplace_back(*reinterpret_cast<const int32_t *>(axes_tensor.GetData() + i * sizeof(int32_t)));
    } else if (tensor_dtype == ge::DT_INT64) {
      axes.emplace_back(*reinterpret_cast<const int64_t *>(axes_tensor.GetData() + i * sizeof(int64_t)));
    } else {
      LOWERING_WARN_RECORD_REASON(false, node, "axes must be int32 or int64");
    }
  }
  return GRAPH_SUCCESS;
}

// Unsqueeze/Squeeze 与 UnsqueezeV3/SqueezeV3 的差异只在 axes 来源：
// 前者是 attr("axes"/"axis")，后者是第 2 个（可选的）常量输入。以下两个 helper 只承担
// axes 已经取到之后的 lowering，保证两条来源的行为一致。
graphStatus LowerUnsqueezeWithAxes(const NodePtr &node, const std::vector<int64_t> &vec_axes) {
  auto x = loop::Load(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  std::vector<ge::Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  std::vector<ge::Expression> output_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), output_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-output symbol shape.");
  for (const auto vec_axe : vec_axes) {
    x = loop::Unsqueeze(x, vec_axe);
  }
  loop::AddReshapeAxisChange(x, dims, output_dims);
  loop::StoreReshape(node->GetOutDataAnchor(0), x);
  return GRAPH_SUCCESS;
}

graphStatus LowerSqueezeWithAxes(const NodePtr &node, std::vector<int64_t> vec_axes) {
  auto x = loop::Load(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  std::vector<ge::Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  if (vec_axes.empty()) {
    for (size_t i = 0UL; i < dims.size(); i++) {
      if (EXPECT_SYMBOL_EQ(Symbol(1), dims[i])) {
        vec_axes.emplace_back(i);
      }
    }
  }
  for (auto &vec_axe : vec_axes) {
    if (vec_axe < 0) {
      vec_axe += static_cast<int64_t>(dims.size());
      LOWERING_WARN_RECORD_REASON(vec_axe >= 0 && static_cast<size_t>(vec_axe) < dims.size(), node,
                                  "Squeeze axis %ld must >= 0 and within rank %zu", vec_axe, dims.size());
    }
  }
  sort(vec_axes.begin(), vec_axes.end());
  for (size_t i = 0; i < vec_axes.size(); i++) {
    x = loop::Squeeze(x, vec_axes[i] - static_cast<int64_t>(i));
  }
  std::vector<ge::Expression> output_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), output_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-output symbol shape.");
  loop::AddReshapeAxisChange(x, dims, output_dims);
  loop::Store(node->GetOutDataAnchor(0), x);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Unsqueeze) {
  std::vector<int64_t> vec_axes;
  GE_ASSERT_TRUE(AttrUtils::GetListInt(node->GetOpDesc(), "axes", vec_axes));
  return LowerUnsqueezeWithAxes(node, vec_axes);
}

REGISTER_LOWERING(Squeeze) {
  std::vector<int64_t> vec_axes;
  GE_ASSERT_TRUE(AttrUtils::GetListInt(node->GetOpDesc(), "axis", vec_axes));
  return LowerSqueezeWithAxes(node, vec_axes);
}

REGISTER_LOWERING(UnsqueezeV3) {
  std::vector<int64_t> vec_axes;
  GE_WARN_ASSERT(GetAxesFromOptionalConstInput(node, vec_axes) == GRAPH_SUCCESS);
  LOWERING_WARN_RECORD_REASON(!vec_axes.empty(), node, "UnsqueezeV3 requires a non-empty axes input");
  return LowerUnsqueezeWithAxes(node, vec_axes);
}

REGISTER_LOWERING(SqueezeV3) {
  std::vector<int64_t> vec_axes;
  GE_WARN_ASSERT(GetAxesFromOptionalConstInput(node, vec_axes) == GRAPH_SUCCESS);
  return LowerSqueezeWithAxes(node, vec_axes);
}

REGISTER_LOWERING(DivNoNan) {
  auto x1 = loop::Load(node->GetInDataAnchor(0));
  auto x2 = loop::Load(node->GetInDataAnchor(1));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(1));
  auto src = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  GE_ASSERT_NOTNULL(src->GetOwnerNode());
  GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  auto dtype = desc->GetDataType();
  loop::LoopVar scalar_var = loop::Scalar("0", dtype);
  vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 1st-input symbol shape.");
  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  auto scalar_zero = loop::Broadcast(scalar_var, status);
  auto is_zero = loop::Eq(x2, scalar_zero);
  auto div_result = loop::Div(x1, x2);
  auto result = loop::Where(is_zero, scalar_zero, div_result);
  loop::Store(node->GetOutDataAnchor(0), result);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(LeakyRelu) {
  float32_t negative_slope = 0.0;
  GE_ASSERT_TRUE(ge::AttrUtils::GetFloat(node->GetOpDesc(), "negative_slope", negative_slope));
  auto x = loop::Load(node->GetInDataAnchor(0));
  auto leakyrelu = loop::LeakyRelu(x, negative_slope);
  loop::Store(node->GetOutDataAnchor(0), leakyrelu);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(LeakyReluGrad) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));

  loop::Index broadcasted_var;
  std::vector<loop::Index> indices_var;
  vector<InDataAnchorPtr> indata_anchors_var;
  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == 2U, node, "Input size must be 2, got %u.",
                              node->GetAllInDataAnchorsSize());
  for (auto &in_anchor : node->GetAllInDataAnchors()) {
    indata_anchors_var.emplace_back(in_anchor);
  }
  GE_WARN_ASSERT_GRAPH_SUCCESS(BroadCastByInDataAnchors(node, indata_anchors_var, indices_var, broadcasted_var));
  auto gradients = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), indices_var[0], broadcasted_var);
  auto features = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices_var[1], broadcasted_var);
  ;

  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  LOWERING_WARN_RECORD_REASON(src != nullptr, node, "Input anchor is nullptr.");
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  LOWERING_WARN_RECORD_REASON(desc != nullptr, node, "Input opdesc is nullptr.");
  auto dtype = desc->GetDataType();
  auto zero = ScalarBroadcast2Size("0.0", dtype, broadcasted_var.size());
  float32_t negative_slope = 0.0f;
  GE_ASSERT_TRUE(ge::AttrUtils::GetFloat(node->GetOpDesc(), "negative_slope", negative_slope));
  std::ostringstream oss;
  oss.precision(7);
  oss << std::fixed << negative_slope;
  std::string slop_str = oss.str();
  auto negative_slop_var = ScalarBroadcast2Size(slop_str, dtype, broadcasted_var.size());

  auto mul_zero = loop::Mul(gradients, negative_slop_var);
  auto gt = loop::Gt(features, zero);
  auto select = loop::Where(gt, gradients, mul_zero);
  loop::Store(node->GetOutDataAnchor(0), select);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Log) {
  auto x = loop::Load(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  auto dtype = desc->GetDataType();
  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);

  float base = -1.0f;
  float scale = 1.0f;
  float shift = 0.0f;
  constexpr double epsilon = 1e-8;
  (void)AttrUtils::GetFloat(node->GetOpDesc(), "base", base);
  GE_ASSERT(base > 0 || std::abs(base - (-1.0)) < epsilon, "Log base should be greater than 0, but got %f", base);
  (void)AttrUtils::GetFloat(node->GetOpDesc(), "scale", scale);
  (void)AttrUtils::GetFloat(node->GetOpDesc(), "shift", shift);

  auto x_log = x;
  if (IsClose(scale, 1.0f) && IsClose(shift, 0.0f)) {
    x_log = loop::Ln(x);
  } else {
    auto x_scale_and_shift = x;
    if (!IsClose(scale, 1.0f)) {
      auto scalar_scale = loop::Broadcast(loop::Scalar(ToPrecString(scale, 7), dtype), status);
      x_scale_and_shift = loop::Mul(x, scalar_scale);
    }
    if (!IsClose(shift, 0.0f)) {
      auto scalar_shift = loop::Broadcast(loop::Scalar(ToPrecString(shift, 7), dtype), status);
      x_scale_and_shift = loop::Add(x_scale_and_shift, scalar_shift);
    }
    x_log = loop::Ln(x_scale_and_shift);
  }

  auto log_base = IsClose(base, -1.0f) ? 1.0f : std::log(base);
  auto base_scale = 1.0f / log_base;
  if (!IsClose(base_scale, 1.0f)) {
    auto res = loop::Mul(x_log, loop::Broadcast(loop::Scalar(ToPrecString(base_scale, 20), dtype), status));
    loop::Store(node->GetOutDataAnchor(0), res);
  } else {
    loop::Store(node->GetOutDataAnchor(0), x_log);
  }
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Pack) {
  constexpr uint32_t kMaxInputForPackTailDim = 16;
  const auto &op_desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op_desc);
  int64_t axis = 0;
  GE_ASSERT_TRUE(AttrUtils::GetInt(op_desc, "axis", axis), "Failed to get attr axis");
  vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetInDataAnchor(0), dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  const auto dim_num = static_cast<int64_t>(dims.size());

  // 1. dim_num = 0, 实际为首轴concat，暂不支持
  LOWERING_WARN_RECORD_REASON(dim_num > 0, node, "Scalar input is not supported now");
  // 2. 非尾轴concat，支持
  // 3. 尾轴concat，输入个数<=kMaxInputForPackTailDim可以走优化后的kernel，支持，大于则不支持
  LOWERING_WARN_RECORD_REASON(
      ((axis != -1) && (axis < dim_num)) || (node->GetAllInDataAnchorsSize() <= kMaxInputForPackTailDim), node,
      "Pack on the last axis and num_inputs(%u) > %u is not supported yet, "
      "input_shape = %s, axis = %ld",
      node->GetAllInDataAnchorsSize(), kMaxInputForPackTailDim, op_desc->GetInputDesc(0U).GetShape().ToString().c_str(),
      axis);
  std::vector<InDataAnchorPtr> inputs;
  for (const auto &in_anchor : node->GetAllInDataAnchors()) {
    GE_ASSERT_NOTNULL(in_anchor);
    inputs.emplace_back(in_anchor);
  }
  if (inputs.size() == 1UL) {
    auto x = loop::Load(inputs[0]);
    x = loop::Unsqueeze(x, axis);
    (void)loop::Store(node->GetOutDataAnchor(0), x);
    return GRAPH_SUCCESS;
  }
  loop::StorePack(node->GetOutDataAnchor(0), inputs, axis);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Reshape) {
  // Reshape只做attr为默认参数，且不进行轴转换，能进行unsqueeze/squeeze的情况。[3,4]->[1,3,4]/[2,1,3]->[2,3]
  const auto &op_desc = node->GetOpDesc();
  int64_t axis = 0;
  int64_t num_axes = -1L;
  GE_WARN_ASSERT(AttrUtils::GetInt(op_desc, "axis", axis), "Failed to get attr axis");
  GE_WARN_ASSERT(AttrUtils::GetInt(op_desc, "num_axes", num_axes), "Failed to get attr num_axes");
  LOWERING_WARN_RECORD_REASON(axis == 0 && num_axes == -1L, node,
                              "Attr axis must be 0 and num_axes must be -1, but got axis=%ld, num_axes=%ld", axis,
                              num_axes);
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape");
  std::vector<Expression> output_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), output_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-output symbol shape.");
  size_t short_idx = 0U;
  std::vector<size_t> mul_idx;
  bool need_realize = false;
  // Shape为a,b <-> a*b 需要realize前面节点及该节点，当前功能后端不支持，直接返回。
  need_realize = (dims.size() > output_dims.size())
                     ? AutofuseUtils::CheckAndMulDetect(dims, output_dims, short_idx, mul_idx)
                     : AutofuseUtils::CheckAndMulDetect(output_dims, dims, short_idx, mul_idx);
  if (need_realize) {
    return GRAPH_SUCCESS;
  }

  auto x = loop::Load(node->GetInDataAnchor(0));
  auto reshape = loop::Reshape(x, dims, output_dims);
  LOWERING_WARN_RECORD_REASON(reshape.IsValid(), node, "no specific reshape pattern matched");
  loop::AddReshapeAxisChange(reshape, dims, output_dims);
  loop::StoreReshape(node->GetOutDataAnchor(0), reshape);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(ExpandDims) {
  auto x = loop::Load(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  std::vector<ge::Expression> input_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, input_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  std::vector<ge::Expression> output_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(node->GetOutDataAnchor(0), output_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-output symbol shape.");
  const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
  ge::Tensor axis_tensor;
  LOWERING_WARN_RECORD_REASON(op.GetInputConstData("axis", axis_tensor) == ge::SUCCESS, node, "Input is dynamic axis");

  int64_t dim = 0;
  const std::vector<int64_t> dims = axis_tensor.GetTensorDesc().GetShape().GetDims();
  LOWERING_WARN_RECORD_REASON(dims.size() <= 1U, node, "ExpandDims axis must be a scalar or vector, got rank %zu",
                              dims.size());
  const int64_t num_axes = dims.empty() ? 1 : dims[0];
  LOWERING_WARN_RECORD_REASON(num_axes > 0, node, "Number of axes must be positive, got %ld", num_axes);
  LOWERING_WARN_RECORD_REASON(axis_tensor.GetData() != nullptr, node, "Axis tensor is nullptr");
  ge::DataType tensor_dtype = axis_tensor.GetTensorDesc().GetDataType();
  for (int64_t i = 0; i < num_axes; i++) {
    if (tensor_dtype == ge::DT_INT32) {
      int32_t axis = *reinterpret_cast<const int32_t *>(axis_tensor.GetData() + i * sizeof(int32_t));
      dim = static_cast<int64_t>(axis);
    } else if (tensor_dtype == ge::DT_INT64) {
      dim = *reinterpret_cast<const int64_t *>(axis_tensor.GetData() + i * sizeof(int64_t));
    } else {
      LOWERING_WARN_RECORD_REASON(false, node, "ExpandDims axis must be int32 or int64, got dtype %d",
                                  static_cast<int>(tensor_dtype));
    }
  }

  x = loop::Unsqueeze(x, dim);
  loop::AddReshapeAxisChange(x, input_dims, output_dims);
  loop::StoreReshape(node->GetOutDataAnchor(0), x);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Select) {
  // 如果cond shape 只有一维且和input0的shape[0]相同时，先进行unsqueeze再和其他输入进行broadcast
  loop::Index broadcasted;
  std::vector<loop::Index> indices;

  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(1));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(2));
  auto cond = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  auto input0 = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  auto input1 = node->GetInDataAnchor(2)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(cond);
  GE_ASSERT_NOTNULL(input0);
  GE_ASSERT_NOTNULL(input1);
  auto cond_desc = cond->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(cond->GetIdx());
  auto input0_desc = input0->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(input0->GetIdx());
  auto input1_desc = input1->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(input1->GetIdx());
  GE_ASSERT_NOTNULL(cond_desc);
  GE_ASSERT_NOTNULL(input0_desc);
  GE_ASSERT_NOTNULL(input1_desc);
  std::vector<Expression> cond_dims;
  std::vector<Expression> input0_dims;
  std::vector<Expression> input1_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(cond, cond_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input0, input0_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 1st-input symbol shape.");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input1, input1_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 2nd-input symbol shape.");

  auto cond_tensor = loop::Load(node->GetInDataAnchor(0));
  if (cond_dims.size() == 1 && input0_dims.size() > 1 && cond_dims[0] == input0_dims[0]) {
    for (size_t i = cond_dims.size(); i < input0_dims.size(); i++) {
      cond_tensor = loop::Unsqueeze(cond_tensor, static_cast<int64_t>(i));
      cond_dims.emplace_back(Symbol(1));
    }
  }
  indices.emplace_back(cond_dims);
  indices.emplace_back(input0_dims);
  indices.emplace_back(input1_dims);

  GE_ASSERT_GRAPH_SUCCESS(Broadcast(indices, broadcasted));
  constexpr size_t input1_idx = 2U;
  auto cond_var = loop::Broadcast(cond_tensor, indices[0], broadcasted);
  auto input1_var = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices[1], broadcasted);
  auto input2_var = loop::Broadcast(loop::Load(node->GetInDataAnchor(input1_idx)), indices[input1_idx], broadcasted);
  loop::Store(node->GetOutDataAnchor(0), loop::Where(cond_var, input1_var, input2_var));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(ApplyAdagradD) {
  loop::Index broadcasted_var;
  std::vector<loop::Index> indices_var;
  vector<InDataAnchorPtr> indata_anchors_var;
  LOWERING_WARN_RECORD_REASON(node->GetAllInDataAnchorsSize() == 4U, node, "Input size must be 4, got %u.",
                              node->GetAllInDataAnchorsSize());
  for (auto &in_anchor : node->GetAllInDataAnchors()) {
    indata_anchors_var.emplace_back(in_anchor);
  }

  GE_WARN_ASSERT_GRAPH_SUCCESS(BroadCastByInDataAnchors(node, indata_anchors_var, indices_var, broadcasted_var));
  auto accum = loop::Load(node->GetInDataAnchor(1));
  auto grad = loop::Load(node->GetInDataAnchor(3));
  bool update_slots = false;
  (void)AttrUtils::GetBool(node->GetOpDesc(), "update_slots", update_slots);
  if (update_slots) {
    loop::Index broadcasted_accum;
    std::vector<loop::Index> indices_accum;
    vector<InDataAnchorPtr> indata_anchors_accum;
    indata_anchors_accum.emplace_back(node->GetInDataAnchor(1));
    indata_anchors_accum.emplace_back(node->GetInDataAnchor(3));
    GE_WARN_ASSERT_GRAPH_SUCCESS(
        BroadCastByInDataAnchors(node, indata_anchors_accum, indices_accum, broadcasted_accum));
    accum = loop::Add(loop::Broadcast(accum, indices_accum[0], broadcasted_accum),
                      loop::Broadcast(loop::Mul(grad, grad), indices_accum[1], broadcasted_accum));
    loop::Store(node->GetOutDataAnchor(1), accum);
    accum = loop::Broadcast(accum, broadcasted_accum, broadcasted_var);
  } else {
    loop::Store(node->GetOutDataAnchor(1), accum);
    accum = loop::Broadcast(accum, indices_var[1], broadcasted_var);
  }
  auto var = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), indices_var[0], broadcasted_var);
  auto lr = loop::Broadcast(loop::Load(node->GetInDataAnchor(2)), indices_var[2], broadcasted_var);
  auto update_step =
      loop::Div(loop::Mul(lr, loop::Broadcast(grad, indices_var[3], broadcasted_var)), loop::Sqrt(accum));
  var = loop::Sub(var, update_step);
  loop::Store(node->GetOutDataAnchor(0), var);
  return GRAPH_SUCCESS;
}

template <typename T>
string FloatToStringWithPrecision(T value) {
  std::ostringstream oss;
  oss << std::setprecision(len_of_num_to_str) << value;
  return oss.str();
}

// 调用处已经调用宏，此函数内部无需重复记录
graphStatus CalculateApplyAdamDScalarStr(const NodePtr &node, string &sub_beta1, string &sub_beta2, string &lr_str) {
  const auto op = ge::OpDescUtils::CreateOperatorFromNode(node);
  ge::Tensor beta1_power, beta2_power, beta1, beta2, lr;
  GE_WARN_ASSERT(op.GetInputConstData("beta1_power", beta1_power) == ge::SUCCESS,
                 "Skip lowering node %s %s as failed to get tensor", node->GetNamePtr(), node->GetTypePtr());
  GE_WARN_ASSERT(op.GetInputConstData("beta2_power", beta2_power) == ge::SUCCESS,
                 "Skip lowering node %s %s as failed to get tensor", node->GetNamePtr(), node->GetTypePtr());
  GE_WARN_ASSERT(op.GetInputConstData("beta1", beta1) == ge::SUCCESS,
                 "Skip lowering node %s %s as failed to get tensor", node->GetNamePtr(), node->GetTypePtr());
  GE_WARN_ASSERT(op.GetInputConstData("beta2", beta2) == ge::SUCCESS,
                 "Skip lowering node %s %s as failed to get tensor", node->GetNamePtr(), node->GetTypePtr());
  GE_WARN_ASSERT(op.GetInputConstData("lr", lr) == ge::SUCCESS, "Skip lowering node %s %s as failed to get tensor",
                 node->GetNamePtr(), node->GetTypePtr());

  vector<ge::Tensor> inputs_sub1 = {beta1};
  vector<ge::Tensor> inputs_sub2 = {beta2};
  vector<ge::Tensor> inputs_lr = {lr, beta1_power, beta2_power};
  sub_beta1 = ProcessScalarTensor(inputs_sub1, [](const vector<TensorValue> &scalar_tensors) -> string {
    return std::visit(
        [](auto &&beta1) -> string {
          using tensor_type = std::decay_t<decltype(beta1)>;
          tensor_type result = static_cast<tensor_type>(1) - beta1;
          return FloatToStringWithPrecision(result);
        },
        scalar_tensors[0]);
  });
  sub_beta2 = ProcessScalarTensor(inputs_sub2, [](const vector<TensorValue> &scalar_tensors) -> string {
    return std::visit(
        [](auto &&beta2) -> string {
          using tensor_type = std::decay_t<decltype(beta2)>;
          tensor_type result = static_cast<tensor_type>(1) - beta2;
          return FloatToStringWithPrecision(result);
        },
        scalar_tensors[0]);
  });
  lr_str = ProcessScalarTensor(inputs_lr, [](const vector<TensorValue> &scalar_tensors) -> string {
    constexpr size_t beta2_power_idx = 2;
    return std::visit(
        [](auto &&lr, auto &&beta1_power, auto &&beta2_power) -> string {
          using tensor_type = std::decay_t<decltype(lr)>;
          if (static_cast<tensor_type>(beta1_power) - static_cast<tensor_type>(1) < 1e-7 &&
              static_cast<tensor_type>(beta1_power) - static_cast<tensor_type>(1) > -1e-7) {
            GELOGW("ApplyAdamD beta1_power must not be equal to 1, but got %f", static_cast<double>(beta1_power));
            return "";
          }
          tensor_type result = static_cast<tensor_type>(lr * (std::sqrt(static_cast<tensor_type>(1) - beta2_power)) /
                                                        (static_cast<tensor_type>(1) - beta1_power));
          return FloatToStringWithPrecision(result);
        },
        scalar_tensors[0], scalar_tensors[1], scalar_tensors[beta2_power_idx]);
  });
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(ApplyAdamD) {
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  LOWERING_WARN_RECORD_REASON(src != nullptr, node, "Input anchor is nullptr.");
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  LOWERING_WARN_RECORD_REASON(desc != nullptr, node, "Input opdesc is nullptr.");
  auto dtype = desc->GetDataType();
  std::vector<ge::Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node, "Failed to get input shape.");
  string sub_beta1_str, sub_beta2_str, lr_str;
  LOWERING_WARN_RECORD_REASON(CalculateApplyAdamDScalarStr(node, sub_beta1_str, sub_beta2_str, lr_str) == GRAPH_SUCCESS,
                              node, "Failed to calculate applyAdamD scalar str.");
  ;
  LOWERING_WARN_RECORD_REASON(!sub_beta1_str.empty() && !sub_beta2_str.empty() && !lr_str.empty(), node,
                              "Some scalar input is empty.");

  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  auto var = loop::Load(node->GetInDataAnchor(0));
  auto m = loop::Load(node->GetInDataAnchor(1));
  auto v = loop::Load(node->GetInDataAnchor(2));
  auto beta1 = loop::Broadcast(loop::Load(node->GetInDataAnchor(6)), status);
  auto sub_beta1 = ScalarBroadcast2Size(sub_beta1_str, dtype, dims.size());
  auto sub_beta2 = ScalarBroadcast2Size(sub_beta2_str, dtype, dims.size());
  auto epsilon = loop::Broadcast(loop::Load(node->GetInDataAnchor(8)), status);
  auto grad = loop::Load(node->GetInDataAnchor(9));
  bool use_nesterov = false;
  (void)AttrUtils::GetBool(node->GetOpDesc(), "use_nesterov", use_nesterov);

  m = loop::Add(m, loop::Mul(sub_beta1, loop::Sub(grad, m)));
  auto lr = ScalarBroadcast2Size(lr_str, dtype, dims.size());
  v = loop::Add(v, loop::Mul(sub_beta2, loop::Sub(loop::Mul(grad, grad), v)));
  if (use_nesterov) {
    var = loop::Sub(var, loop::Mul(lr, loop::Div(loop::Add(loop::Mul(m, beta1), loop::Mul(sub_beta1, grad)),
                                                 loop::Add(epsilon, loop::Sqrt(v)))));
  } else {
    var = loop::Sub(var, loop::Mul(lr, loop::Div(m, loop::Add(epsilon, loop::Sqrt(v)))));
  }

  loop::Store(node->GetOutDataAnchor(0), var);
  loop::Store(node->GetOutDataAnchor(1), m);
  loop::Store(node->GetOutDataAnchor(2), v);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(ApplyGradientDescent) {
  loop::Index broadcasted;
  std::vector<loop::Index> indices;
  vector<InDataAnchorPtr> indata_anchors;
  for (auto &in_anchor : node->GetAllInDataAnchors()) {
    indata_anchors.emplace_back(in_anchor);
  }
  GE_WARN_ASSERT_GRAPH_SUCCESS(BroadCastByInDataAnchors(node, indata_anchors, indices, broadcasted));
  size_t correct_input_num = 3U;
  LOWERING_WARN_RECORD_REASON(indices.size() == correct_input_num, node, "Input size must be %zu, got %zu.",
                              correct_input_num, indices.size());
  auto var = loop::Load(node->GetInDataAnchor(0));
  auto alpha = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices[1], broadcasted);
  auto delta = loop::Broadcast(loop::Load(node->GetInDataAnchor(2)), indices[2], broadcasted);

  var = loop::Sub(var, loop::Mul(delta, alpha));
  loop::Store(node->GetOutDataAnchor(0), var);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Elu) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  const auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  GE_ASSERT_NOTNULL(src->GetOwnerNode());
  GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
  const auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  const auto dtype = desc->GetDataType();
  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  const auto x = loop::Load(node->GetInDataAnchor(0));
  float alpha = 1.0f;
  float scale = 1.0f;
  float input_scale = 1.0f;
  (void)AttrUtils::GetFloat(node->GetOpDesc(), "alpha", alpha);
  (void)AttrUtils::GetFloat(node->GetOpDesc(), "scale", scale);
  (void)AttrUtils::GetFloat(node->GetOpDesc(), "input_scale", input_scale);

  std::ostringstream oss;
  oss.precision(7);            // 设置小数点后位数
  oss << std::fixed << alpha;  // 固定小数格式
  std::string alpha_str = oss.str();

  std::ostringstream oss1;
  oss1.precision(7);            // 设置小数点后位数
  oss1 << std::fixed << scale;  // 固定小数格式
  std::string scale_str = oss1.str();

  std::ostringstream oss2;
  oss2.precision(7);                  // 设置小数点后位数
  oss2 << std::fixed << input_scale;  // 固定小数格式
  std::string input_scale_str = oss2.str();

  const loop::LoopVar scalar_zero_var = loop::Scalar("0", dtype);
  const loop::LoopVar scalar_one_var = loop::Scalar("1", dtype);
  const auto scalar_alpha_var = loop::Scalar(alpha_str, dtype);
  const auto scalar_scale_var = loop::Scalar(scale_str, dtype);
  const auto scalar_input_scale_var = loop::Scalar(input_scale_str, dtype);

  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  auto zero = loop::Broadcast(scalar_zero_var, status);
  auto one = loop::Broadcast(scalar_one_var, status);
  auto alpha_var = loop::Broadcast(scalar_alpha_var, status);
  auto scale_var = loop::Broadcast(scalar_scale_var, status);
  auto input_scale_var = loop::Broadcast(scalar_input_scale_var, status);

  auto negRes = loop::Sub(loop::Exp(loop::Mul(loop::Minimum(x, zero), input_scale_var)), one);
  const auto y = loop::Mul(loop::Add(loop::Mul(negRes, alpha_var), loop::Maximum(x, zero)), scale_var);
  loop::Store(node->GetOutDataAnchor(0), y);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(EluGrad) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  const auto grads = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(grads);
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(1));
  const auto activate = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(activate);
  GE_ASSERT_NOTNULL(activate->GetOwnerNode());
  GE_ASSERT_NOTNULL(activate->GetOwnerNode()->GetOpDesc());
  const auto desc = activate->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(activate->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  const auto dtype = desc->GetDataType();

  std::vector<Expression> grads_dims;
  std::vector<Expression> activate_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(grads, grads_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(activate, activate_dims) == GRAPH_SUCCESS, node,
                              "Failed to get 1st-input symbol shape.");
  loop::Index broadcast;
  std::vector<loop::Index> indices;
  indices.emplace_back(grads_dims);
  indices.emplace_back(activate_dims);
  GE_ASSERT_GRAPH_SUCCESS(Broadcast(indices, broadcast));
  const auto dims_size = std::max(grads_dims.size(), activate_dims.size());
  std::vector<loop::BroadcastOp::DimKind> status(dims_size, loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims_size, loop::BroadcastOp::DimKind::NEW_AXIS);
  const auto grads_var = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), indices[0], broadcast);
  const auto activate_var = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices[1], broadcast);
  const loop::LoopVar scalar_zero_var = loop::Scalar("0", dtype);
  const auto zero = loop::Broadcast(scalar_zero_var, status);
  const loop::LoopVar scalar_one_var = loop::Scalar("1", dtype);
  const auto one = loop::Broadcast(scalar_one_var, status);

  auto min_res = loop::Minimum(activate_var, zero);
  auto add_res = loop::Add(min_res, one);
  loop::Store(node->GetOutDataAnchor(0), loop::Mul(add_res, grads_var));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(TanhGrad) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(1));
  const auto input_y = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  const auto input_dy = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(input_y);
  GE_ASSERT_NOTNULL(input_dy);
  GE_ASSERT_NOTNULL(input_y->GetOwnerNode());
  GE_ASSERT_NOTNULL(input_dy->GetOwnerNode());
  GE_ASSERT_NOTNULL(input_y->GetOwnerNode()->GetOpDesc());
  GE_ASSERT_NOTNULL(input_dy->GetOwnerNode()->GetOpDesc());
  const auto desc0 = input_y->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(input_y->GetIdx());
  const auto desc1 = input_dy->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(input_dy->GetIdx());
  GE_ASSERT_NOTNULL(desc0);
  GE_ASSERT_NOTNULL(desc1);
  const auto dtype0 = desc0->GetDataType();
  GE_ASSERT(dtype0 != DT_COMPLEX32 && dtype0 != DT_COMPLEX64 && dtype0 != DT_COMPLEX128);
  const auto dtype1 = desc1->GetDataType();
  GE_ASSERT(dtype1 != DT_COMPLEX32 && dtype1 != DT_COMPLEX64 && dtype1 != DT_COMPLEX128);
  LOWERING_WARN_RECORD_REASON(dtype0 == dtype1, node, "The shape of y and dy must the same.");

  std::vector<Expression> y_dims;
  std::vector<Expression> dy_dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input_y, y_dims) == GRAPH_SUCCESS, node,
                              "Failed to get input_y symbol shape");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input_dy, dy_dims) == GRAPH_SUCCESS, node,
                              "Failed to get input_dy symbol shape");
  loop::Index broadcast;
  std::vector<loop::Index> indices;
  indices.emplace_back(y_dims);
  indices.emplace_back(dy_dims);
  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcast) == GRAPH_SUCCESS, node, "Failed to apply input broadcast");
  const auto y = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), indices[0], broadcast);
  const auto dy = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices[1], broadcast);
  const auto dims_size = std::max(y_dims.size(), dy_dims.size());
  std::vector<loop::BroadcastOp::DimKind> status(dims_size, loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims_size, loop::BroadcastOp::DimKind::NEW_AXIS);

  const loop::LoopVar scalar_one_var = loop::Scalar("1", dtype0);
  const auto one = loop::Broadcast(scalar_one_var, status);

  loop::Store(node->GetOutDataAnchor(0), loop::Mul(dy, loop::Sub(one, loop::Mul(y, y))));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(FusedMulAddN) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(1));
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(2));
  auto input0 = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  auto input1 = node->GetInDataAnchor(1)->GetPeerOutAnchor();
  auto input2 = node->GetInDataAnchor(2)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(input0);
  GE_ASSERT_NOTNULL(input1);
  GE_ASSERT_NOTNULL(input2);
  std::vector<Expression> input0_exp;
  std::vector<Expression> input1_exp;
  std::vector<Expression> input2_exp;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input0, input0_exp) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input1, input1_exp) == GRAPH_SUCCESS, node,
                              "Failed to get 1st-input symbol shape");
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(input2, input2_exp) == GRAPH_SUCCESS, node,
                              "Failed to get 2nd-input symbol shape");
  loop::Index broadcasted;
  std::vector<loop::Index> indices;
  indices.emplace_back(input0_exp);
  indices.emplace_back(input1_exp);
  indices.emplace_back(input2_exp);
  LOWERING_WARN_RECORD_REASON(Broadcast(indices, broadcasted) == GRAPH_SUCCESS, node,
                              "Failed to apply input broadcast");
  auto x1 = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), indices[0], broadcasted);
  auto x2 = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices[1], broadcasted);
  auto x3 = loop::Broadcast(loop::Load(node->GetInDataAnchor(2)), indices[2], broadcasted);
  auto mul_res = loop::Mul(x1, x3);
  auto add_res = loop::Add(mul_res, x2);
  loop::Store(node->GetOutDataAnchor(0), add_res);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(L2Loss) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  GE_ASSERT_NOTNULL(src->GetOwnerNode());
  GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  auto dtype = desc->GetDataType();
  auto x1 = loop::Load(node->GetInDataAnchor(0));
  auto square_res = loop::Mul(x1, x1);
  vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node, "Failed to get input shape");
  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  loop::LoopVar scalar_value = loop::Scalar("0.5", dtype);
  auto scalar_value_brc = loop::Broadcast(scalar_value, status);
  auto mul_res = loop::Mul(square_res, scalar_value_brc);
  std::vector<size_t> reduced_axis;
  for (size_t i = 0U; i < dims.size(); i++) {
    reduced_axis.emplace_back(i);
  }
  loop::StoreReduction(loop::ReduceType::SUM, node->GetOutDataAnchor(0), mul_res, dims, reduced_axis);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(BNInferenceD) {
  LOWERING_WARN_RECORD_REASON((node->GetInDataAnchor(0) != nullptr && node->GetInDataAnchor(1) != nullptr &&
                               node->GetInDataAnchor(2) != nullptr),
                              node, "One of the inputs is nullptr");
  bool exist_scale = node->GetInDataAnchor(3) != nullptr && node->GetInDataAnchor(3)->GetPeerOutAnchor() != nullptr;
  bool exist_b = node->GetInDataAnchor(4) != nullptr && node->GetInDataAnchor(4)->GetPeerOutAnchor() != nullptr;

  std::vector<loop::Index> indices_var;
  loop::Index broadcasted_var;
  auto x = loop::Load(node->GetInDataAnchor(0));
  if (exist_scale && exist_b) {
    vector<InDataAnchorPtr> indata_anchors_var = {node->GetInDataAnchor(0), node->GetInDataAnchor(1),
                                                  node->GetInDataAnchor(2), node->GetInDataAnchor(3),
                                                  node->GetInDataAnchor(4)};
    GE_WARN_ASSERT_GRAPH_SUCCESS(BroadCastByInDataAnchors(node, indata_anchors_var, indices_var, broadcasted_var));
    auto mean = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices_var[1], broadcasted_var);
    auto variance = loop::Broadcast(loop::Load(node->GetInDataAnchor(2)), indices_var[2], broadcasted_var);
    auto scale = loop::Broadcast(loop::Load(node->GetInDataAnchor(3)), indices_var[3], broadcasted_var);
    auto b = loop::Broadcast(loop::Load(node->GetInDataAnchor(4)), indices_var[4], broadcasted_var);
    loop::Store(node->GetOutDataAnchor(0), loop::Add(loop::Mul(loop::Mul(variance, loop::Add(x, mean)), scale), b));
  } else if (exist_scale) {
    vector<InDataAnchorPtr> indata_anchors_var = {node->GetInDataAnchor(0), node->GetInDataAnchor(1),
                                                  node->GetInDataAnchor(2), node->GetInDataAnchor(3)};
    GE_WARN_ASSERT_GRAPH_SUCCESS(BroadCastByInDataAnchors(node, indata_anchors_var, indices_var, broadcasted_var));
    LOWERING_WARN_RECORD_REASON((indices_var.size() == 4), node, "Exist_scale, indices_var size is %zu, expected 4",
                                indices_var.size());
    auto mean = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices_var[1], broadcasted_var);
    auto variance = loop::Broadcast(loop::Load(node->GetInDataAnchor(2)), indices_var[2], broadcasted_var);
    auto scale = loop::Broadcast(loop::Load(node->GetInDataAnchor(3)), indices_var[3], broadcasted_var);
    loop::Store(node->GetOutDataAnchor(0), loop::Mul(loop::Mul(variance, loop::Add(x, mean)), scale));
  } else {
    vector<InDataAnchorPtr> indata_anchors_var = {node->GetInDataAnchor(0), node->GetInDataAnchor(1),
                                                  node->GetInDataAnchor(2)};
    GE_WARN_ASSERT_GRAPH_SUCCESS(BroadCastByInDataAnchors(node, indata_anchors_var, indices_var, broadcasted_var));
    LOWERING_WARN_RECORD_REASON((indices_var.size() == 3), node,
                                "No exist_scale and not_exist_b, indices_var size is %zu, expected 3",
                                indices_var.size());
    auto mean = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices_var[1], broadcasted_var);
    auto variance = loop::Broadcast(loop::Load(node->GetInDataAnchor(2)), indices_var[2], broadcasted_var);
    loop::Store(node->GetOutDataAnchor(0), loop::Mul(variance, loop::Add(x, mean)));
  }
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Axpy) {
  loop::Index broadcasted;
  std::vector<loop::Index> indices;
  vector<InDataAnchorPtr> indata_anchors;
  for (auto &in_anchor : node->GetAllInDataAnchors()) {
    indata_anchors.emplace_back(in_anchor);
  }

  GE_WARN_ASSERT_GRAPH_SUCCESS(BroadCastByInDataAnchors(node, indata_anchors, indices, broadcasted));
  LOWERING_WARN_RECORD_REASON(indices.size() == 2, node, "Input size must be 2, got %zu.", indices.size());
  auto x1 = loop::Broadcast(loop::Load(node->GetInDataAnchor(0)), indices[0], broadcasted);
  auto x2 = loop::Broadcast(loop::Load(node->GetInDataAnchor(1)), indices[1], broadcasted);
  float32_t alpha = 0.8;
  const auto &op_desc = node->GetOpDesc();
  GE_ASSERT_NOTNULL(op_desc);
  AttrUtils::GetFloat(op_desc, "alpha", alpha);
  loop::Store(node->GetOutDataAnchor(0), loop::Axpy(x1, x2, alpha));
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(Log1p) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  GE_ASSERT_NOTNULL(src->GetOwnerNode());
  GE_ASSERT_NOTNULL(src->GetOwnerNode()->GetOpDesc());
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  GE_ASSERT_NOTNULL(desc);
  auto dtype = desc->GetDataType();
  LOWERING_WARN_RECORD_REASON((dtype == DT_FLOAT) || (dtype == DT_FLOAT16), node,
                              "Only FLOAT16 and FLOAT are supported, got dtype %d.", static_cast<int>(dtype));
  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node, "Failed to get input shape.");
  auto x = loop::Load(node->GetInDataAnchor(0));
  auto one = ScalarBroadcast2Size("1.0", dtype, dims.size());
  auto neg_one = ScalarBroadcast2Size("-1.0", dtype, dims.size());
  auto inf = ScalarBroadcast2Size("inf", dtype, dims.size());
  auto input_add_one = loop::Add(x, one);
  auto input_mid = loop::Add(input_add_one, neg_one);
  input_mid = loop::Div(x, input_mid);
  auto output = loop::Ln(input_add_one);
  output = loop::Mul(output, input_mid);
  output = loop::Where(loop::Ne(input_add_one, one), output, x);
  output = loop::Where(loop::Ne(input_add_one, inf), output, input_mid);
  loop::Store(node->GetOutDataAnchor(0), output);
  return GRAPH_SUCCESS;
}

REGISTER_LOWERING(AscendQuant) {
  GE_ASSERT_NOTNULL(node->GetInDataAnchor(0));
  auto src = node->GetInDataAnchor(0)->GetPeerOutAnchor();
  GE_ASSERT_NOTNULL(src);
  std::vector<Expression> dims;
  LOWERING_WARN_RECORD_REASON(loop::GetBufferShape(src, dims) == GRAPH_SUCCESS, node,
                              "Failed to get 0th-input symbol shape.");
  auto desc = src->GetOwnerNode()->GetOpDesc()->GetOutputDescPtr(src->GetIdx());
  LOWERING_WARN_RECORD_REASON(desc != nullptr, node, "Input opdesc is nullptr.");
  auto dtype = desc->GetDataType();

  float32_t scale = 0.0f;
  float32_t offset = 0.0f;
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetFloat(node->GetOpDesc(), "scale", scale), node,
                              "Failed to get scale from opdesc.");
  LOWERING_WARN_RECORD_REASON(AttrUtils::GetFloat(node->GetOpDesc(), "offset", offset), node,
                              "Failed to get offset from opdesc.");

  bool sqrt_mode = false;
  (void)AttrUtils::GetBool(node->GetOpDesc(), "sqrt_mode", sqrt_mode);
  if (sqrt_mode) {
    scale = std::sqrt(scale);
  }

  std::string round_mode = "Round";
  (void)AttrUtils::GetStr(node->GetOpDesc(), "round_mode", round_mode);
  LOWERING_WARN_RECORD_REASON(round_mode == "Round", node,
                              "Round mode %s is not supported, only default Round is supported.", round_mode.c_str());

  int32_t dst_type = static_cast<int32_t>(ge::DT_INT8);
  (void)AttrUtils::GetInt(node->GetOpDesc(), "dst_type", dst_type);
  LOWERING_WARN_RECORD_REASON(static_cast<ge::DataType>(dst_type) != ge::DT_BOOL, node,
                              "Dst type does not support bool.");

  auto x = loop::Load(node->GetInDataAnchor(0));
  std::ostringstream scale_oss;
  scale_oss.precision(20);
  scale_oss << std::fixed << scale;
  auto scale_var = loop::Scalar(scale_oss.str(), dtype);
  std::ostringstream offset_oss;
  offset_oss.precision(20);
  offset_oss << std::fixed << offset;
  auto offset_var = loop::Scalar(offset_oss.str(), dtype);

  std::vector<loop::BroadcastOp::DimKind> status(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  status.resize(dims.size(), loop::BroadcastOp::DimKind::NEW_AXIS);
  scale_var = loop::Broadcast(scale_var, status);
  offset_var = loop::Broadcast(offset_var, status);

  auto scaled = loop::Mul(x, scale_var);
  auto shifted = loop::Add(scaled, offset_var);
  auto dst_dtype = static_cast<ge::DataType>(dst_type);
  if (dtype == ge::DT_FLOAT && dst_dtype != ge::DT_FLOAT && dst_dtype != ge::DT_FLOAT16) {
    shifted = loop::Cast(shifted, ge::DT_FLOAT16);
  }
  auto rounded = loop::Round(shifted);
  auto casted = loop::Cast(rounded, dst_dtype);
  loop::Store(node->GetOutDataAnchor(0), casted);
  return GRAPH_SUCCESS;
}
}  // namespace ge
