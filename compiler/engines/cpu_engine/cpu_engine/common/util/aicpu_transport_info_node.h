/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 自研通路的 NodeDef 数据模型。
// AicpuTransDymEntryInfo 表示动态输入或输出的名称、索引和数量。
// AicpuTransNodeDefInfo 表示算子名、属性、输入、输出及动态输入输出，并负责
// NodeDef 载荷的记录解码。
//
#ifndef AICPU_ENGINE_TRANSPORT_INFO_NODE_H_
#define AICPU_ENGINE_TRANSPORT_INFO_NODE_H_
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include "aicpu_transport_info_attr.h"

namespace ge {
namespace aicpu_trans {
class AicpuTransDymEntryInfo {
 public:
  static constexpr uint16_t kWireMapKeyTag = ToTag(AicpuTransTag::kDymKey);
  void SetKey(const std::string &value) {
    wire::SetWireTlvField(Key_, value);
  }
  const std::string &GetKey() const {
    return wire::GetWireTlvField(Key_);
  }
  void SetIdx(const int32_t value) {
    wire::SetWireTlvField(Idx_, value);
  }
  int32_t GetIdx() const {
    return wire::GetWireTlvField(Idx_);
  }
  void SetNum(const int32_t value) {
    wire::SetWireTlvField(Num_, value);
  }
  int32_t GetNum() const {
    return wire::GetWireTlvField(Num_);
  }

 private:
  WireTlvField<std::string, true> Key_;
  WireTlvField<int32_t> Idx_;
  WireTlvField<int32_t> Num_;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kDymKey), Key_);
    visitor.VisitMember(ToTag(AicpuTransTag::kDymIdx), Idx_);
    visitor.VisitMember(ToTag(AicpuTransTag::kDymNum), Num_);
  }
};

class AicpuTransNodeDefInfo {
 public:
  // The common wire decoder does not dispatch per-entry frame hooks. Decode
  // attribute map entries here so their oneof case is maintained correctly.
  AicpuTransStatus DecodePayload(const uint8_t *data, const size_t size) {
    return wire::ProcessRecords(data, size, [this](uint16_t tag, const uint8_t *payload, size_t payload_size) {
      if (tag != ToTag(AicpuTransTag::kAttrEntry)) {
        return wire::WireTlvDecodeFrame<AicpuWireSchema>(tag, payload, payload_size, *this);
      }
      bool has_key = false;
      return wire::ProcessRecords(payload, payload_size,
                                  [this, &has_key](uint16_t field, const uint8_t *value, size_t value_size) {
                                    if (field == AicpuTransAttrEntryInfo::kWireMapKeyTag) {
                                      Attrs_.entries.emplace_back();
                                      has_key = true;
                                    }
                                    if (!has_key) {
                                      return AicpuTransStatus::kInvalidFormat;
                                    }
                                    return Attrs_.entries.back().DecodeFrame(field, value, value_size);
                                  });
    });
  }
  void SetOp(const std::string &value) {
    wire::SetWireTlvField(Op_, value);
  }
  const std::string &GetOp() const {
    return wire::GetWireTlvField(Op_);
  }
  AicpuTransAttrEntryInfo &AddAttr() {
    return wire::AddWireTlvItem(Attrs_);
  }
  size_t GetAttrCount() const {
    return wire::GetWireTlvItemCount(Attrs_);
  }
  AicpuTransStatus GetAttr(const size_t index, const AicpuTransAttrEntryInfo *&value) const {
    return wire::GetWireTlvItem(Attrs_, index, value);
  }
  // map 读语义：同 key 后写生效（与 protobuf map 一致），未命中返回 kInvalidParam
  AicpuTransStatus FindAttr(const std::string &key, const AicpuTransAttrValueInfo *&value) const {
    const AicpuTransAttrEntryInfo *entry = nullptr;
    const auto status = FindWireEntry(Attrs_.entries, key, entry);
    if (status != AicpuTransStatus::kOk) {
      return status;
    }
    value = &entry->GetValue();
    return AicpuTransStatus::kOk;
  }
  AicpuTransTensorInfo &AddInput() {
    return wire::AddWireTlvItem(Inputs_);
  }
  size_t GetInputCount() const {
    return wire::GetWireTlvItemCount(Inputs_);
  }
  AicpuTransStatus GetInput(const size_t index, const AicpuTransTensorInfo *&value) const {
    return wire::GetWireTlvItem(Inputs_, index, value);
  }
  AicpuTransTensorInfo &AddOutput() {
    return wire::AddWireTlvItem(Outputs_);
  }
  size_t GetOutputCount() const {
    return wire::GetWireTlvItemCount(Outputs_);
  }
  AicpuTransStatus GetOutput(const size_t index, const AicpuTransTensorInfo *&value) const {
    return wire::GetWireTlvItem(Outputs_, index, value);
  }
  AicpuTransDymEntryInfo &AddDymInput() {
    return wire::AddWireTlvItem(DymInputs_);
  }
  size_t GetDymInputCount() const {
    return wire::GetWireTlvItemCount(DymInputs_);
  }
  AicpuTransStatus GetDymInput(const size_t index, const AicpuTransDymEntryInfo *&value) const {
    return wire::GetWireTlvItem(DymInputs_, index, value);
  }
  AicpuTransStatus FindDymInput(const std::string &key, const AicpuTransDymEntryInfo *&value) const {
    return FindWireEntry(DymInputs_.entries, key, value);
  }
  AicpuTransDymEntryInfo &AddDymOutput() {
    return wire::AddWireTlvItem(DymOutputs_);
  }
  size_t GetDymOutputCount() const {
    return wire::GetWireTlvItemCount(DymOutputs_);
  }
  AicpuTransStatus GetDymOutput(const size_t index, const AicpuTransDymEntryInfo *&value) const {
    return wire::GetWireTlvItem(DymOutputs_, index, value);
  }
  AicpuTransStatus FindDymOutput(const std::string &key, const AicpuTransDymEntryInfo *&value) const {
    return FindWireEntry(DymOutputs_.entries, key, value);
  }

  // v5：NodeDef 解码回归纯表驱动（记录级钩子退役）——op/inputs/outputs 走框架注册表，
  // attrs/dym 走框架 WireTlvMap 容器解码（容器内 kAttrKey/kDymKey 必现锚点开新条目，
  // 其余帧经 WireTlvDecodeFrame 分派进当前条目；AttrEntry 自身的 DecodePayload 钩子承载
  // oneof 分支切换语义，对"单帧载荷"输入同样成立——钩子内 ProcessRecords 幂等解析恰一帧）
  // 同 key 多条目按线序全部保留（对齐 protobuf map 线语义），读侧 Find* 反向查找实现后写生效。

 private:
  template <typename Entry>
  static AicpuTransStatus FindWireEntry(const std::vector<Entry> &entries, const std::string &key,
                                        const Entry *&value) {
    for (size_t index = entries.size(); index > 0U; --index) {
      if (entries[index - 1U].GetKey() == key) {
        value = &entries[index - 1U];
        return AicpuTransStatus::kOk;
      }
    }
    return AicpuTransStatus::kInvalidParam;
  }

  WireTlvField<std::string> Op_;
  // v5：map 集合改 WireTlvMap——多 entry 共用一个容器帧（省逐 entry 帧头），框架经
  // kWireMapKeyTag 交替解码（同 key 后写生效语义由 Find* 反向查找保证，与 protobuf map 线序一致）
  wire::WireTlvMap<AicpuTransAttrEntryInfo> Attrs_;
  std::vector<AicpuTransTensorInfo> Inputs_;
  std::vector<AicpuTransTensorInfo> Outputs_;
  wire::WireTlvMap<AicpuTransDymEntryInfo> DymInputs_;
  wire::WireTlvMap<AicpuTransDymEntryInfo> DymOutputs_;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kOp), Op_);
    visitor.VisitMember(ToTag(AicpuTransTag::kAttrEntry), Attrs_);
    visitor.VisitMember(ToTag(AicpuTransTag::kInput), Inputs_);
    visitor.VisitMember(ToTag(AicpuTransTag::kOutput), Outputs_);
    visitor.VisitMember(ToTag(AicpuTransTag::kDymInputEntry), DymInputs_);
    visitor.VisitMember(ToTag(AicpuTransTag::kDymOutputEntry), DymOutputs_);
  }
};

}  // namespace aicpu_trans
}  // namespace ge

#endif  // AICPU_ENGINE_TRANSPORT_INFO_NODE_H_
