/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// Construct the ordinary AiCPU node payload from graph metadata.
#ifndef AICPU_ENGINE_NODEDEF_WIRE_BUILDER_H_
#define AICPU_ENGINE_NODEDEF_WIRE_BUILDER_H_

#include <string>

#include "aicpu_transport_info.h"
#include "cpu_engine_util.h"

namespace aicpu {
// Construct a TLV node without creating a protobuf object.
ge::Status BuildAicpuNodeDefWire(const ge::OpDescPtr &op_desc_ptr, ge::aicpu_trans::AicpuTransNodeDefInfo &node_def);

// Serialize a TLV node into the specified byte attribute.
ge::Status InsertAicpuNodeDefWireToOp(const ge::OpDescPtr &op_desc_ptr,
                                      const ge::aicpu_trans::AicpuTransNodeDefInfo &node_def,
                                      const std::string &attr_name);

// ---- 统一分发入口：按所属图的 OM 模式选择 TLV/PB 构造并写入对应属性 ----
// 对应既有调用形态 BuildAicpuNodeDef + InsertAicpuNodeDefToOp(kCustomizedOpDef) 的替换
ge::Status BuildAndInsertAicpuNodeDef(const ge::OpDescPtr &op_desc_ptr, const ge::ComputeGraphPtr &graph);

}  // namespace aicpu

#endif  // AICPU_ENGINE_NODEDEF_WIRE_BUILDER_H_
