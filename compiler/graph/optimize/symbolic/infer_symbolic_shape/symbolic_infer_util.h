/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_CXX_COMPILER_GRAPH_OPTIMIZE_AUTOFUSE_SYMBOLIC_INFER_SYMBOLIC_SHAPE_SYMBOLIC_SHAPE_INFER_UTIL_H_
#define AIR_CXX_COMPILER_GRAPH_OPTIMIZE_AUTOFUSE_SYMBOLIC_INFER_SYMBOLIC_SHAPE_SYMBOLIC_SHAPE_INFER_UTIL_H_
#include <functional>
#include <set>

#include "ge_common/ge_common_api_types.h"
#include "graph/symbolizer/symbolic.h"
#include "exe_graph/runtime/infer_symbol_context.h"
#include "common/checker.h"
#include "op_impl_infer_symbol_shape.h"
#include "framework/common/util.h"
#include "graph/node.h"

namespace ge {
using CustomInferSymbolFunc = std::function<graphStatus(gert::InferSymbolContext *)>;
const Expression kSymbolZero{Symbol(0)};
const Expression kSymbolOne{Symbol(1)};
const Expression kSymbolTwo{Symbol(2)};
// 值符号化仅针对shape/索引类小tensor，值符号化/推导的size准入与值依赖前向触发共用的
// 元素数上限，超限不符号化、不产生D2H与host输入契约开销
constexpr int64_t kMaxSymbolizeValueElemNum = 400;

#define GE_UNSUPPORTED_IF_NULL(exp, ...)                                          \
  do {                                                                            \
    if (exp == nullptr) {                                                         \
      auto msg = CreateErrorMsg(__VA_ARGS__);                                     \
      GELOGW("unsupported assert failed: %s", (msg.empty() ? #exp : msg.data())); \
      return ge::UNSUPPORTED;                                                     \
    }                                                                             \
  } while (false)

#define GE_UNSUPPORTED_IF(exp, ...)                                               \
  do {                                                                            \
    if (exp) {                                                                    \
      auto msg = CreateErrorMsg(__VA_ARGS__);                                     \
      GELOGW("unsupported assert failed: %s", (msg.empty() ? #exp : msg.data())); \
      return ge::UNSUPPORTED;                                                     \
    }                                                                             \
  } while (false)

class SymbolicInferUtil {
 public:
  // 非断言版常量整数取值：仅当表达式确为整数常量时成功，否则返回 UNSUPPORTED 由调用方降级。
  // 符号化会把外部构造的 DT_FLOAT 常量等转为 RealDouble/Rational，直接调用 GetConstValue
  // 会触发底层 Integer 类型断言并打 ERROR，消费外部常量数据时统一经此接口取值。
  static graphStatus TryGetConstInt(const Expression &expr, int64_t &value);

  template <typename T1, typename T2>
  static bool IsDimValid(const T1 shape_size, const T2 dim_value) {
    int64_t minimum_num = static_cast<int64_t>(shape_size) * static_cast<int64_t>(-1);
    int64_t maximum_num = static_cast<int64_t>(shape_size) - 1;
    return static_cast<int64_t>(dim_value) >= minimum_num && static_cast<int64_t>(dim_value) <= maximum_num;
  }

  template <typename T>
  static graphStatus ReduceDimsWithoutKeepDims(const gert::SymbolShape *x_shape, const std::vector<T> &axes_dims,
                                               const size_t axes_size, gert::SymbolShape *output_shape) {
    T dim_num = x_shape->GetDimNum();
    output_shape->Clear();
    for (T j = 0; j < dim_num; ++j) {
      bool reduce_flag = false;
      for (size_t i = 0; i < axes_size; ++i) {
        if (!IsDimValid(dim_num, axes_dims[i])) {
          GELOGE(PARAM_INVALID, "axes_dims[%zu]:%ld is invalid, dim_num:%ld", i, static_cast<int64_t>(axes_dims[i]),
                 static_cast<int64_t>(dim_num));
          return PARAM_INVALID;
        }
        T dim = axes_dims[i] < 0 ? axes_dims[i] + dim_num : axes_dims[i];
        if (dim == j) {
          reduce_flag = true;
          break;
        }
      }
      if (!reduce_flag) {
        output_shape->AppendDim(x_shape->GetDim(j));
      }
    }
    GELOGD("ReduceDimsWithoutKeepDims is SUCCESS");
    return GRAPH_SUCCESS;
  }

  template <typename T>
  static graphStatus ReduceDimsWithKeepDims(const gert::SymbolShape *x_shape, const std::vector<T> &axes_dims,
                                            const size_t axes_size, gert::SymbolShape *output_shape) {
    T dim_num = x_shape->GetDimNum();
    const bool is_scalar = dim_num == 0;
    *output_shape = *x_shape;
    if (is_scalar) {
      // no need to update output shape, when input is scalar
      return GRAPH_SUCCESS;
    }
    for (size_t i = 0; i < axes_size; ++i) {
      if (!IsDimValid(dim_num, axes_dims[i])) {
        GELOGE(PARAM_INVALID, "axes_dims[%zu]:%ld is invalid, dim_num:%ld", i, static_cast<int64_t>(axes_dims[i]),
               static_cast<int64_t>(dim_num));
        return PARAM_INVALID;
      }
      T dim = axes_dims[i] < 0 ? axes_dims[i] + dim_num : axes_dims[i];
      output_shape->SetDim(dim, Symbol(1));
    }
    GELOGD("ReduceDimsWithKeepDims is SUCCESS");
    return GRAPH_SUCCESS;
  }

  template <typename T>
  static graphStatus ReduceDims(const gert::SymbolShape *x_shape, const gert::SymbolTensor *axes_tensor,
                                size_t axes_size, const bool keep_dims, gert::SymbolShape *output_shape) {
    const auto exps = GetSymbolicValues(*axes_tensor);
    std::vector<T> axes_dims_const;
    axes_dims_const.resize(axes_size);
    for (size_t i = 0; i < axes_size; ++i) {
      if (exps[i].GetConstValue<T>(axes_dims_const[i]) == false) {
        return UNSUPPORTED;
      }
    }
    if (keep_dims) {
      return ReduceDimsWithKeepDims<T>(x_shape, axes_dims_const, axes_size, output_shape);
    }
    return ReduceDimsWithoutKeepDims<T>(x_shape, axes_dims_const, axes_size, output_shape);
  }

  // 拷出符号值的整体副本；无符号值时返回空vector（SymbolTensor公开面只提供逐元素接口）
  static std::vector<ge::Expression> GetSymbolicValues(const gert::SymbolTensor &tensor) {
    std::vector<ge::Expression> values;
    const size_t value_num = tensor.GetValueCount();
    values.reserve(value_num);
    for (size_t i = 0U; i < value_num; ++i) {
      values.push_back(tensor.GetValue(i));
    }
    return values;
  }

  // 拷出符号Shape的所有维度（SymbolShape公开面只提供逐元素接口）
  static std::vector<ge::Expression> GetSymbolDims(const gert::SymbolShape &shape) {
    std::vector<ge::Expression> dims;
    const size_t dim_num = shape.GetDimNum();
    dims.reserve(dim_num);
    for (size_t i = 0U; i < dim_num; ++i) {
      dims.push_back(shape.GetDim(i));
    }
    return dims;
  }

  // 将维度整体拷入符号Shape
  static void SetSymbolDims(gert::SymbolShape &shape, const std::vector<ge::Expression> &dims) {
    shape.SetDimNum(dims.size());
    for (size_t i = 0U; i < dims.size(); ++i) {
      shape.SetDim(i, dims[i]);
    }
  }

  // 将维度整体拷入符号张量的符号Shape
  static void SetSymbolDims(gert::SymbolTensor &tensor, const std::vector<ge::Expression> &dims) {
    gert::SymbolShape shape;
    SetSymbolDims(shape, dims);
    tensor.SetOriginSymbolShape(shape);
  }

  // 将符号值整体拷入；values为空时写入显式空值（HasValue为true且个数为0），与无符号值区分
  static void SetSymbolicValues(gert::SymbolTensor &tensor, const std::vector<ge::Expression> &values) {
    tensor.SetValueCount(values.size());
    for (size_t i = 0U; i < values.size(); ++i) {
      tensor.SetValue(i, values[i]);
    }
  }

  static std::string VectorExpressionToStr(const std::vector<ge::Expression> &vec) {
    std::string result = "[";
    for (size_t i = 0; i < vec.size(); ++i) {
      result += (vec[i].Str().get());
      if (i < vec.size() - 1) {
        result += ", ";
      }
    }
    result += "]";
    return result;
  }

  static std::string VectorToStr(const std::vector<int64_t> &vec) {
    std::string result = "[";
    for (size_t i = 0; i < vec.size(); ++i) {
      result += std::to_string(vec[i]);
      if (i < vec.size() - 1) {
        result += ", ";
      }
    }
    result += "]";
    return result;
  }
  /**
   * 广播单个维度 `lhs` 与 `rhs`，按静态判定与 hint 路由仅生成最小必要正向 guard，避免级联 `!=` 冗余 guard。
   * @param lhs 左维度表达式
   * @param rhs 右维度表达式
   * @param out 广播后的维度表达式
   * @return SUCCESS 为成功
   */
  static Status BroadcastDim(const Expression &lhs, const Expression &rhs, Expression &out);

  /**
   * 广播`shapes`，生成`b_shape`，并标记`need_broadcast`。
   * @param shapes 输入的shape，每个元素是一个shape，每个shape是一个维度数组
   * @param b_shape 广播后输出的shape，如果不需要广播，那么`b_shape`为空
   * @return SUCCESS为成功
   */
  static Status Broadcast(const std::vector<std::vector<Expression>> &shapes, std::vector<Expression> &b_shape);
  static std::string DumpSymbolTensor(const gert::SymbolTensor &symbolic_tensor);
  static bool IsSupportCondNode(const NodePtr &node);
  static NodePtr GetCondInput(const NodePtr &node);
  // 唯一的输入值依赖判断(op输入级)，点亮/推导/切图三方共用：
  // ①space_registry 中的 InputsDataDependency 声明；
  // ir map为空或instance->ir映射失败时①不参与判定，不打挂) ‖ ②op_infer_depends声明，
  // 任一命中即为值依赖，均不满足视为非值依赖
  static bool IsInputValueDependent(const OpDescPtr &op_desc, size_t instance_index);
  // 查找算子注册的自定义 infer_symbol；SymbolicInferOp 优先于 OpImplFunctionsV2::infer_symbol。
  static CustomInferSymbolFunc FindCustomInferSymbolFunc(const OpDescPtr &op_desc);
  // Data 节点级准入：优先复用所属图的声明驱动逆向分析结果及缓存。
  // 直连声明路径仅受尺寸限制；间接路径额外要求整型 dtype 和全静态 Shape。
  // 游离或无合法输入索引的节点回退到 Legacy 局部检查，兼容既有单节点调用。
  static bool NeedSymbolizeValueDataNode(const Node *data_node);
  // 以增量 insert 语义返回需要值符号化的图输入索引，计算结果缓存到图 attr。
  // 平面图执行声明驱动逆向分析；含子图的图完整回退到 Legacy 逐 Data 检查。
  static Status GetNeedSymbolizeValueInputIdxs(const ComputeGraphPtr &graph,
                                               std::set<size_t> &need_symbolize_value_idxs);
};

// 统一推导 Reshape 输出维度。已知目标维乘积为 1 时直接保留输入元素数表达式；
// 其他含 -1 的场景输出符号商并登记整除 guard，hint 仅用于分支判定与合法性校验。
graphStatus InferReshapeDims(const gert::SymbolShape &input_shape, const gert::SymbolTensor &shape_tensor,
                             std::vector<Expression> &dims);
}  // namespace ge

#endif  // AIR_CXX_COMPILER_GRAPH_OPTIMIZE_AUTOFUSE_SYMBOLIC_INFER_SYMBOLIC_SHAPE_SYMBOLIC_SHAPE_INFER_UTIL_H_
