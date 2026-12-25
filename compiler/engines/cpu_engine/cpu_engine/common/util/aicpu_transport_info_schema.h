/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 自研通路参数传输的 WireTLV 协议定义。
// 本文件定义协议版本、记录和字段标签、已注册标签集合以及传输状态类型。
// WireTLV 的帧切分、varint、zigzag、浮点位模式、presence、oneof 和 map 机制
// 由 framework/common/wire/wire_tlv.h 提供。
//
#ifndef AICPU_ENGINE_TRANSPORT_INFO_SCHEMA_H_
#define AICPU_ENGINE_TRANSPORT_INFO_SCHEMA_H_
#include <algorithm>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "aicpu_param_format.h"
#include "framework/common/wire/wire_tlv.h"

namespace ge {
namespace aicpu_trans {
// AicpuTransTag 定义 WireTLV 记录、集合和字段的稳定标签。
// AicpuWireSchema 定义协议身份和已注册标签集合。
using AicpuTransStatus = wire::WireStatus;
using wire::WireTlvField;
using wire::WireTlvRecordField;

enum class AicpuTransTag : uint16_t {
  // 记录/集合标签（0x00xx）
  kNodeDef = 0x0001U,
  kTensorShape = 0x0002U,  // 保留：记录类型标签，不直接上线
  kTensor = 0x0003U,       // 保留：记录类型标签，不直接上线
  kAttrValue = 0x0004U,    // 保留：记录类型标签，不直接上线
  kArrayValue = 0x0005U,   // 保留：记录类型标签，不直接上线
  kListListInt = 0x0006U,  // 保留：记录类型标签，不直接上线
  kListInt = 0x0007U,      // 保留：记录类型标签，不直接上线
  kAttrEntry = 0x0010U,
  kInput = 0x0011U,
  kOutput = 0x0012U,
  kDymInputEntry = 0x0013U,
  kDymOutputEntry = 0x0014U,
  kListIntItem = 0x0015U,
  // NODE_DEF 字段（0x01xx）
  kOp = 0x0101U,
  // TENSOR_SHAPE 字段（0x02xx）
  kDims = 0x0201U,
  kUnknownRank = 0x0202U,
  kDataFormat = 0x0203U,
  // TENSOR 字段（0x03xx）
  kTensorShapeField = 0x0301U,
  kTensorType = 0x0302U,
  kMemDevice = 0x0303U,
  kTensorName = 0x0304U,
  kDataPtr = 0x0305U,
  kDataSize = 0x0306U,
  // ATTR_VALUE oneof 分支（0x04xx）
  kVArray = 0x0401U,  // v2 包装层，v3 已退役（线上不再编码；已知 tag，解码显式拒绝）
  kVS = 0x0402U,
  kVI = 0x0403U,
  kVF = 0x0404U,
  kVB = 0x0405U,
  kVType = 0x0406U,
  kVShape = 0x0407U,
  kVTensor = 0x0408U,
  kVListListInt = 0x0409U,
  // ARRAY_VALUE 字段（0x05xx）
  kASList = 0x0501U,
  kAIList = 0x0502U,
  kAFList = 0x0503U,
  kBList = 0x0504U,
  kATypeList = 0x0505U,
  kAShapeList = 0x0506U,
  kATensorList = 0x0507U,
  // LIST_INT 字段（0x07xx）
  kListI = 0x0701U,
  // ATTR_ENTRY 字段（0x10xx）
  kAttrKey = 0x1001U,
  kAttrValueField = 0x1002U,  // v2 包装层，v3 已退役（线上不再编码；已知 tag，解码显式拒绝）
  // DYM_ENTRY 字段（0x13xx）
  kDymKey = 0x1301U,
  kDymIdx = 0x1302U,
  kDymNum = 0x1303U
};

constexpr uint16_t ToTag(const AicpuTransTag tag) {
  return static_cast<uint16_t>(tag);
}

struct AicpuWireSchema {
  // 协议身份常量集中定义于 aicpu_param_format.h（候选、未注册，登记后冻结）
  static constexpr uint32_t kMagic = kAicpuNodeDefWireMagic;
  // v5：map 集合容器化（WireTlvMap——attrs/dym 多 entry 共用一个容器帧）；帧规格同 v4
  static constexpr uint16_t kVersion = kAicpuParamTlvVersion;

  static constexpr uint16_t kRegisteredTags[] = {ToTag(AicpuTransTag::kNodeDef),
                                                 ToTag(AicpuTransTag::kTensorShape),
                                                 ToTag(AicpuTransTag::kTensor),
                                                 ToTag(AicpuTransTag::kAttrValue),
                                                 ToTag(AicpuTransTag::kArrayValue),
                                                 ToTag(AicpuTransTag::kListListInt),
                                                 ToTag(AicpuTransTag::kListInt),
                                                 ToTag(AicpuTransTag::kAttrEntry),
                                                 ToTag(AicpuTransTag::kInput),
                                                 ToTag(AicpuTransTag::kOutput),
                                                 ToTag(AicpuTransTag::kDymInputEntry),
                                                 ToTag(AicpuTransTag::kDymOutputEntry),
                                                 ToTag(AicpuTransTag::kListIntItem),
                                                 ToTag(AicpuTransTag::kOp),
                                                 ToTag(AicpuTransTag::kDims),
                                                 ToTag(AicpuTransTag::kUnknownRank),
                                                 ToTag(AicpuTransTag::kDataFormat),
                                                 ToTag(AicpuTransTag::kTensorShapeField),
                                                 ToTag(AicpuTransTag::kTensorType),
                                                 ToTag(AicpuTransTag::kMemDevice),
                                                 ToTag(AicpuTransTag::kTensorName),
                                                 ToTag(AicpuTransTag::kDataPtr),
                                                 ToTag(AicpuTransTag::kDataSize),
                                                 ToTag(AicpuTransTag::kVArray),
                                                 ToTag(AicpuTransTag::kVS),
                                                 ToTag(AicpuTransTag::kVI),
                                                 ToTag(AicpuTransTag::kVF),
                                                 ToTag(AicpuTransTag::kVB),
                                                 ToTag(AicpuTransTag::kVType),
                                                 ToTag(AicpuTransTag::kVShape),
                                                 ToTag(AicpuTransTag::kVTensor),
                                                 ToTag(AicpuTransTag::kVListListInt),
                                                 ToTag(AicpuTransTag::kASList),
                                                 ToTag(AicpuTransTag::kAIList),
                                                 ToTag(AicpuTransTag::kAFList),
                                                 ToTag(AicpuTransTag::kBList),
                                                 ToTag(AicpuTransTag::kATypeList),
                                                 ToTag(AicpuTransTag::kAShapeList),
                                                 ToTag(AicpuTransTag::kATensorList),
                                                 ToTag(AicpuTransTag::kListI),
                                                 ToTag(AicpuTransTag::kAttrKey),
                                                 ToTag(AicpuTransTag::kAttrValueField),
                                                 ToTag(AicpuTransTag::kDymKey),
                                                 ToTag(AicpuTransTag::kDymIdx),
                                                 ToTag(AicpuTransTag::kDymNum)};
  static constexpr size_t kRegisteredTagCount = sizeof(kRegisteredTags) / sizeof(kRegisteredTags[0]);

  static bool IsKnownTag(const uint16_t tag) {
    return std::binary_search(kRegisteredTags, kRegisteredTags + kRegisteredTagCount, tag);
  }
};

namespace aicpu_wire_detail {
using wire::MemberRegHelper;

// v5：UpsertWireEntry 已退役——解码改走框架 WireTlvMap 容器（条目全保留 + 读侧后写生效）
}  // namespace aicpu_wire_detail

}  // namespace aicpu_trans
}  // namespace ge

#endif  // AICPU_ENGINE_TRANSPORT_INFO_SCHEMA_H_
