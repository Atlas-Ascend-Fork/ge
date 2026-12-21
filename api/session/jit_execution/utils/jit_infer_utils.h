/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef CANN_GRAPH_ENGINE_JIT_INFER_UTILS_H
#define CANN_GRAPH_ENGINE_JIT_INFER_UTILS_H

#include <set>
#include "ge/ge_api_types.h"
#include "graph/compute_graph.h"
#include "graph/preprocess/graph_prepare.h"
#include "graph/optimize/graph_optimize.h"
#include "graph/utils/graph_utils_ex.h"
#include "exe_graph/runtime/runtime_tensor.h"

namespace ge {
class JitInferUtils {
 public:
  static Status InferSymbolForGraph(const ComputeGraphPtr &graph, const std::vector<GeTensor> &inputs,
                                    std::vector<NodePtr> &inferred_nodes,
                                    const std::map<std::string, std::string> &graph_options = {});

  static Status PrepareBeforeInferSymbol(const ComputeGraphPtr &graph, const std::vector<GeTensor> &inputs,
                                         const std::map<std::string, std::string> &graph_options = {});

  static Status InferGraphAndGetInferredNodes(const ComputeGraphPtr &graph, const std::vector<GeTensor> &inputs,
                                              std::vector<NodePtr> &inferred_nodes);

  // 收集图(通常是 remaining 图)中"必须保留在 host"的输入索引：cond ∪ value-dependent。
  // 同时会把 value-dependent 结果缓存为该图的属性，供后续符号化复用同一集合。
  static Status GetNeedHostInputIdxs(const ComputeGraphPtr &graph, std::set<size_t> &need_host_idxs);
};
}  // namespace ge

#endif  // CANN_GRAPH_ENGINE_JIT_INFER_UTILS_H
