/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "jit_input_utils.h"
#include "common/checker.h"
#include "common/memory/tensor_trans_utils.h"
#include "framework/common/debug/ge_log.h"
#include "ge/ge_allocator.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/op_type_utils.h"

namespace ge {
Status JitInputUtils::BuildByHostIdxs(const std::vector<gert::Tensor> &ori_inputs,
                                      const std::set<size_t> &need_host_idxs, std::vector<gert::Tensor> &compile_inputs,
                                      aclrtStream stream) {
  compile_inputs = TensorTransUtils::ShareFromGertTenosrs(ori_inputs);
  std::vector<size_t> d2h_idxs;
  d2h_idxs.reserve(need_host_idxs.size());
  for (const size_t data_idx : need_host_idxs) {
    if (data_idx < compile_inputs.size() &&
        !gert::TensorPlacementUtils::IsOnHost(compile_inputs[data_idx].GetPlacement())) {
      d2h_idxs.emplace_back(data_idx);
    }
  }
  if (d2h_idxs.empty()) {
    return SUCCESS;
  }
  GELOGI("synchronize stream before D2H, input_count[%zu].", d2h_idxs.size());
  GE_ASSERT_RT_OK(aclrtSynchronizeStream(stream));
  for (const size_t data_idx : d2h_idxs) {
    GELOGI("input[%zu] need copy data to host.", data_idx);
    gert::Tensor host_tensor;
    GE_ASSERT_SUCCESS(TensorTransUtils::TransGertTensorToHost(compile_inputs[data_idx], host_tensor));
    compile_inputs[data_idx] = std::move(host_tensor);
  }
  return SUCCESS;
}

Status JitInputUtils::MarkHostTensorInputs(const ComputeGraphPtr &graph, const std::vector<gert::Tensor> &inputs) {
  GE_ASSERT_NOTNULL(graph);
  for (const auto &node : graph->GetDirectNode()) {
    if (node == nullptr || !OpTypeUtils::IsDataNode(node->GetType())) {
      continue;
    }
    const auto &op_desc = node->GetOpDesc();
    GE_ASSERT_NOTNULL(op_desc);
    int32_t data_index = -1;
    (void)AttrUtils::GetInt(op_desc, ATTR_NAME_INDEX, data_index);
    if (data_index < 0 || static_cast<size_t>(data_index) >= inputs.size()) {
      continue;
    }
    if (gert::TensorPlacementUtils::IsOnHost(inputs[static_cast<size_t>(data_index)].GetPlacement())) {
      (void)AttrUtils::SetBool(op_desc, ATTR_NAME_HOST_TENSOR_AS_MODEL_INPUT, true);
      GELOGI("mark data node input index %d as host tensor.", data_index);
    }
  }
  return SUCCESS;
}

Status JitInputUtils::FastPathInputsOnHost(const std::vector<gert::Tensor> &inputs,
                                           const std::set<size_t> &need_host_idxs, bool &inputs_on_host) {
  inputs_on_host = true;
  for (const auto data_idx : need_host_idxs) {
    if (data_idx >= inputs.size() || gert::TensorPlacementUtils::IsOnHost(inputs[data_idx].GetPlacement())) {
      continue;
    }
    GELOGI("Input[%zu] need on host in fast path but placement is device, fallback to full process.", data_idx);
    inputs_on_host = false;
    break;
  }
  return SUCCESS;
}

Status JitInputUtils::FreeInputsAllocByJit(std::vector<MemBlock *> &input_blocks) {
  for (auto &mem_block : input_blocks) {
    if (mem_block == nullptr) {
      continue;
    }
    mem_block->Free();
    // 置空保证幂等：重复调用(如失败清理后再由 guard 兜底)不会二次释放
    mem_block = nullptr;
  }
  return SUCCESS;
}
}  // namespace ge
