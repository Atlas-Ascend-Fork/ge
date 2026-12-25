/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 参数传输协议身份（纯协议层，零 GE/protobuf 依赖）：wire schema 头、GE 生产/校验侧、
// device 消费侧（opbase/canndev 副本）共用本文件，因此**禁止**在此引入 metadef/framework 头；
// GE 编译侧在 aicpu_nodedef_wire_builder.cc 中读取所属图的 OM 模式属性。
//
// 协议身份常量（wire magic）均为候选值、未注册：小端首字节 0x01 与合法 protobuf 码流首字节
// （≥0x08）取值域互斥，全局占用情况待协议注册方确认，登记后冻结。
#ifndef AICPU_ENGINE_PARAM_FORMAT_H_
#define AICPU_ENGINE_PARAM_FORMAT_H_

#include <cstddef>
#include <cstdint>

namespace ge {
// 普通 AiCPU CC NodeDef 的线格式。
enum class AicpuParamFormat : int32_t { kInvalid = -1, kProtobuf = 0, kTlv = 1 };

// NodeDef TLV 线格式版本。
constexpr int32_t kAicpuParamTlvVersion = 5;

// 协议身份常量（候选、未注册，登记后冻结）：wire schema 头从这里取值，禁止两处定义
constexpr uint32_t kAicpuNodeDefWireMagic = 0x4E445601U;  // CC NodeDef

// 载荷格式探测：以 wire magic 识别 TLV 载荷（小端首 4 字节比对）
inline bool IsAicpuTlvPayload(const uint8_t *data, const size_t size, const uint32_t magic) {
  if ((data == nullptr) || (size < sizeof(uint32_t))) {
    return false;
  }
  const auto head = static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8U) |
                    (static_cast<uint32_t>(data[2]) << 16U) | (static_cast<uint32_t>(data[3]) << 24U);
  return head == magic;
}
}  // namespace ge

#endif  // AICPU_ENGINE_PARAM_FORMAT_H_
