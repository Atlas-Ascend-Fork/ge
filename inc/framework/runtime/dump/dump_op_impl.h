/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_FRAMEWORK_RUNTIME_DUMP_DUMP_OP_IMPL_H_
#define GE_FRAMEWORK_RUNTIME_DUMP_DUMP_OP_IMPL_H_

#include <memory>
#include <string>
#include <vector>
#include "framework/common/ge_types.h"
#include "framework/runtime/dump/model_dump_c_api.h"
#include "framework/runtime/dump/dump_transport_info.h"

namespace ge {
namespace dump {

// ========================================================================
// DumpOp 类，自定义算子的 dump 使用
// ========================================================================
class DumpOp {
 public:
  DumpOp() = default;
  ~DumpOp();
  Status ExecutorDumpOp(const std::string &op_name, aclrtStream stream);
  Status BuildTaskInputs(const GertModelTaskDesc &task_desc, const std::string &model_name,
                         const std::string &root_graph_name);
  Status BuildTaskOutputs(const GertModelTaskDesc &task_desc, const std::string &model_name,
                          const std::string &root_graph_name);

  static Status SetTaskBasicInfo(const GertModelTaskDesc &task_desc, DumpTransTaskInfo *task);
  DumpTransportInfo &GetDumpTransportInfo() {
    return dump_transport_info_;
  }

 private:
  Status SubmitSerializedPayload(const std::string &op_name);
  Status LaunchDumpKernel(const std::string &op_name, aclrtStream stream) const;
  Status FillTlvInputTensors(DumpTransTaskInfo *task, const GertModelTaskDesc &task_desc, const std::string &model_name,
                             const std::string &root_graph_name) const;
  Status FillTlvOutputTensors(DumpTransTaskInfo *task, const GertModelTaskDesc &task_desc,
                              const std::string &model_name, const std::string &root_graph_name) const;

  Status PayloadMallocAndMemcpy(const std::vector<uint8_t> &payload);
  void *payload_dev_mem_ = nullptr;
  size_t payload_dev_mem_capacity_ = 0U;
  void *payload_size_dev_mem_ = nullptr;
  DumpTransportInfo dump_transport_info_;
};

using DumpOpPtr = std::unique_ptr<DumpOp>;

class DumpOpImpl {
 public:
  DumpOp *GetInputDumpOp(const std::string &op_name) {
    (void)op_name;
    return AddDumpOp();
  }

  DumpOp *GetOutputDumpOp(const std::string &op_name) {
    (void)op_name;
    return AddDumpOp();
  }

  void Clear() {
    custom_dump_ops_.clear();
  }

 private:
  DumpOp *AddDumpOp() {
    custom_dump_ops_.emplace_back(std::make_unique<DumpOp>());
    return custom_dump_ops_.back().get();
  }
  std::vector<DumpOpPtr> custom_dump_ops_;
};

}  // namespace dump
}  // namespace ge

#endif  // GE_FRAMEWORK_RUNTIME_DUMP_DUMP_OP_IMPL_H_
