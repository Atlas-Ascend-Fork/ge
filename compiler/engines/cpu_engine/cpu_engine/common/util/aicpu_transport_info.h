/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 自研通路参数传输的公共聚合头文件。
// 本文件聚合 AicpuTransTensorShapeInfo、AicpuTransTensorInfo、
// AicpuTransArrayValueInfo、AicpuTransListIntInfo、AicpuTransListListIntInfo、
// AicpuTransAttrValueInfo、AicpuTransAttrEntryInfo、AicpuTransDymEntryInfo 和
// AicpuTransNodeDefInfo，并提供完整的 WireTLV 序列化、反序列化和尺寸测量功能。
// 数据模型提供字段 Set/Get/Has、集合 Add/Get/Find 以及分支解码接口。
// AicpuNodeDefTransport 是顶层传输对象，负责协议版本查询、NodeDef 访问、清理、
// WireTLV 序列化、编码尺寸测量和反序列化。
//
#ifndef AICPU_ENGINE_TRANSPORT_INFO_H_
#define AICPU_ENGINE_TRANSPORT_INFO_H_
#include "aicpu_transport_info_node.h"

namespace ge {
namespace aicpu_trans {
// AicpuNodeDefTransport 管理一个顶层 NodeDef，提供协议版本查询、NodeDef 访问、
// 清理、序列化、编码尺寸测量和反序列化。
class AicpuNodeDefTransport {
 public:
  static constexpr uint32_t kTopRecordCount = 1U;

  uint16_t GetVersion() const {
    return AicpuWireSchema::kVersion;
  }
  AicpuTransNodeDefInfo &MutableNodeDef() {
    return node_def_;
  }
  const AicpuTransNodeDefInfo &GetNodeDef() const {
    return node_def_;
  }
  void Clear() {
    node_def_ = AicpuTransNodeDefInfo{};
  }

  // 序列化：失败无部分提交（buffer 不被修改）；成功以 swap 接管
  AicpuTransStatus Serialize(std::vector<uint8_t> &buffer) {
    wire::WireTlvEncoder encoder;
    wire::WriteCommonHeader<AicpuWireSchema>(encoder, kTopRecordCount);
    encoder.WriteRecord(ToTag(AicpuTransTag::kNodeDef), node_def_);
    if (encoder.status != AicpuTransStatus::kOk) {
      return encoder.status;
    }
    wire::FillWireTlvTotalSize(encoder.bytes);
    buffer.swap(encoder.bytes);
    return AicpuTransStatus::kOk;
  }

  // 尺寸测量：v4 框架的 WriteRecord 内置"先数后写"（count-first），单遍即产出真实字节流，
  // 无独立计数模式接口；测量即完整编码一次后取长度（Measure==Serialize 恒等，无两份算法漂移）
  AicpuTransStatus MeasureEncodedSize(size_t &size) {
    std::vector<uint8_t> measured;
    const auto status = Serialize(measured);
    if (status != AicpuTransStatus::kOk) {
      return status;
    }
    size = measured.size();
    return AicpuTransStatus::kOk;
  }

  // 反序列化：解到临时对象、全部校验通过后提交，失败不修改本对象（无部分提交）
  AicpuTransStatus Deserialize(const uint8_t *data, const size_t size) {
    AicpuTransNodeDefInfo parsed;
    bool has_node_def = false;
    uint64_t count = 0U;
    const auto status = wire::DecodeWireTlvRecords<AicpuWireSchema>(
        data, size,
        [&parsed, &has_node_def, &count](const uint16_t tag, const uint8_t *payload,
                                         const size_t payload_size) -> AicpuTransStatus {
          ++count;
          if (tag == ToTag(AicpuTransTag::kNodeDef)) {
            if (has_node_def) {
              return AicpuTransStatus::kInvalidFormat;
            }
            has_node_def = true;
            return wire::WireTlvDecodeRecord<AicpuWireSchema>(payload, payload_size, parsed);
          }
          if (AicpuWireSchema::IsKnownTag(tag)) {
            return AicpuTransStatus::kInvalidFormat;
          }
          return AicpuTransStatus::kOk;
        });
    if (status != AicpuTransStatus::kOk) {
      return status;
    }
    if (!has_node_def || (count != wire::GetRecordCountFromHeader(data, size))) {
      return AicpuTransStatus::kInvalidFormat;
    }
    node_def_ = std::move(parsed);
    return AicpuTransStatus::kOk;
  }

 private:
  AicpuTransNodeDefInfo node_def_;
};
}  // namespace aicpu_trans
}  // namespace ge

#endif  // AICPU_ENGINE_TRANSPORT_INFO_H_
