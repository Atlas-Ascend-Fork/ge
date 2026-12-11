/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef CANN_GRAPH_ENGINE_JIT_INPUT_UTILS_H
#define CANN_GRAPH_ENGINE_JIT_INPUT_UTILS_H

#include <set>
#include <vector>
#include "ge/ge_api_types.h"
#include "graph/compute_graph.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "acl/acl_rt.h"

namespace ge {
class MemBlock;

// JIT 编译/执行输入相关的辅助方法集合。
class JitInputUtils {
 public:
  // 依据已计算好的"必须保留在 host"的输入索引构造 compile_inputs：
  // 普通输入共享原始 device/host 数据；device 侧的 need-host 输入共享一次流同步后批量 D2H。
  // 这些输入可能来自前序 EP 在 stream 上异步写入的 device 输出，同步 memcpy 不感知 stream，读前必须等流。
  // 本函数不访问任何共享图(sliced/remaining graph)，可在共享锁外执行，避免持锁跨越设备同步。
  static Status BuildByHostIdxs(const std::vector<gert::Tensor> &ori_inputs, const std::set<size_t> &need_host_idxs,
                                std::vector<gert::Tensor> &compile_inputs, aclrtStream stream);

  // 在 GEP 编译图上把"以 host tensor 作为模型输入"的 data 节点打标(依据 inputs 的 placement)。
  static Status MarkHostTensorInputs(const ComputeGraphPtr &graph, const std::vector<gert::Tensor> &inputs);

  // 快速路径判断：need_host_idxs(调用方传入的 EP 固化集合，cond ∪ value-dependent)输入是否都已位于 host；
  // 不满足返回 SUCCESS + inputs_on_host=false(降级)。只做 placement 判断，不访问图。
  static Status FastPathInputsOnHost(const std::vector<gert::Tensor> &inputs, const std::set<size_t> &need_host_idxs,
                                     bool &inputs_on_host);

  // 释放由 JIT 分配的输入 device 内存块(幂等：释放后置空，允许失败清理后再次由 guard 兜底)。
  static Status FreeInputsAllocByJit(std::vector<MemBlock *> &input_blocks);
};
}  // namespace ge

#endif  // CANN_GRAPH_ENGINE_JIT_INPUT_UTILS_H
