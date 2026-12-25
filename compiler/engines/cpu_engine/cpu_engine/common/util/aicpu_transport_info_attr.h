/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 自研通路的属性值数据模型。
// AicpuTransAttrValueInfo 表示 AttrValue 的 oneof 分支、presence 状态及分支解码。
// AicpuTransAttrEntryInfo 表示属性名与属性值，并负责属性帧的解码分发。
//
#ifndef AICPU_ENGINE_TRANSPORT_INFO_ATTR_H_
#define AICPU_ENGINE_TRANSPORT_INFO_ATTR_H_
#include <string>
#include <vector>
#include "aicpu_transport_info_value.h"

namespace ge {
namespace aicpu_trans {
class AicpuTransAttrValueInfo {
 public:
  enum class Case { kNone = 0, kArray, kS, kI, kF, kB, kType, kShape, kTensor, kListListInt };

  Case GetCase() const {
    return case_;
  }

  void SetArray(const AicpuTransArrayValueInfo &value) {
    ClearBranches();
    Array_ = value;
    case_ = Case::kArray;
    // v3：0x0401 包装层退役，分支标记由列表字段自证；全空时兜底显式空列表（count=0 帧）
    if (!Array_.HasAnyListMarked()) {
      Array_.MarkDefaultBranch();
    }
  }
  const AicpuTransArrayValueInfo &GetArray() const {
    return Array_;
  }
  bool HasArray() const {
    return case_ == Case::kArray;
  }
  void SetS(const std::string &value) {
    ClearBranches();
    wire::SetWireTlvField(S_, value);
    case_ = Case::kS;
  }
  const std::string &GetString() const {
    return wire::GetWireTlvField(S_);
  }
  bool HasS() const {
    return wire::HasWireTlvField(S_);
  }
  void SetI(const int64_t value) {
    ClearBranches();
    wire::SetWireTlvField(I_, value);
    case_ = Case::kI;
  }
  int64_t GetI() const {
    return wire::GetWireTlvField(I_);
  }
  bool HasI() const {
    return wire::HasWireTlvField(I_);
  }
  void SetF(const float value) {
    ClearBranches();
    wire::SetWireTlvField(F_, value);
    case_ = Case::kF;
  }
  float GetF() const {
    return wire::GetWireTlvField(F_);
  }
  bool HasF() const {
    return wire::HasWireTlvField(F_);
  }
  void SetB(const bool value) {
    ClearBranches();
    wire::SetWireTlvField(B_, value);
    case_ = Case::kB;
  }
  bool GetB() const {
    return wire::GetWireTlvField(B_);
  }
  bool HasB() const {
    return wire::HasWireTlvField(B_);
  }
  void SetType(const int32_t value) {
    ClearBranches();
    wire::SetWireTlvField(Type_, value);
    case_ = Case::kType;
  }
  int32_t GetType() const {
    return wire::GetWireTlvField(Type_);
  }
  bool HasType() const {
    return wire::HasWireTlvField(Type_);
  }
  void SetShape(const AicpuTransTensorShapeInfo &value) {
    ClearBranches();
    wire::SetWireTlvRecordField(Shape_, value);
    case_ = Case::kShape;
  }
  const AicpuTransTensorShapeInfo &GetShape() const {
    return wire::GetWireTlvRecordField(Shape_);
  }
  bool HasShape() const {
    return wire::HasWireTlvRecordField(Shape_);
  }
  void SetTensor(const AicpuTransTensorInfo &value) {
    ClearBranches();
    wire::SetWireTlvRecordField(Tensor_, value);
    case_ = Case::kTensor;
  }
  const AicpuTransTensorInfo &GetTensor() const {
    return wire::GetWireTlvRecordField(Tensor_);
  }
  bool HasTensor() const {
    return wire::HasWireTlvRecordField(Tensor_);
  }
  void SetListListInt(const AicpuTransListListIntInfo &value) {
    ClearBranches();
    wire::SetWireTlvRecordField(ListListInt_, value);
    case_ = Case::kListListInt;
  }
  const AicpuTransListListIntInfo &GetListListInt() const {
    return wire::GetWireTlvRecordField(ListListInt_);
  }
  bool HasListListInt() const {
    return wire::HasWireTlvRecordField(ListListInt_);
  }

  // 值帧分发（v3：AttrEntry 记录级钩子逐帧调用）：oneof 分支切换 + 单帧解码进对应成员；
  // 0x0402~0x0409 为标量/消息分支，0x0501~0x0507 平铺进 kArray 分支（多帧同分支合并，对齐 pb ListValue）
  AicpuTransStatus DecodeValueFrame(const uint16_t tag, const uint8_t *payload, const size_t size) {
    const Case branch = TagToBranch(tag);
    if (branch == Case::kNone) {
      return AicpuTransStatus::kInvalidParam;
    }
    if (branch != case_) {
      ClearBranches();
      case_ = branch;
    }
    wire::WireTlvDecoder<AicpuWireSchema> decoder(tag, payload, size);
    aicpu_wire_detail::MemberRegHelper::Register(*this, decoder);
    return decoder.status;
  }

  // 平铺注册表对外入口：v3 起值分支字段直挂 AttrEntry 记录（0x1002 包装层已退役）
  template <typename Visitor>
  void RegisterValueMembers(Visitor &visitor) {
    RegisterMembers(visitor);
  }

  // tag → oneof 分支：0x0501~0x0507 任一出现即 kArray（0x0401 判别帧已退役）
  static Case TagToBranch(const uint16_t tag) {
    if ((tag >= ToTag(AicpuTransTag::kASList)) && (tag <= ToTag(AicpuTransTag::kATensorList))) {
      return Case::kArray;
    }
    switch (static_cast<AicpuTransTag>(tag)) {
      case AicpuTransTag::kVS:
        return Case::kS;
      case AicpuTransTag::kVI:
        return Case::kI;
      case AicpuTransTag::kVF:
        return Case::kF;
      case AicpuTransTag::kVB:
        return Case::kB;
      case AicpuTransTag::kVType:
        return Case::kType;
      case AicpuTransTag::kVShape:
        return Case::kShape;
      case AicpuTransTag::kVTensor:
        return Case::kTensor;
      case AicpuTransTag::kVListListInt:
        return Case::kListListInt;
      default:
        return Case::kNone;
    }
  }

 private:
  void ClearBranches() {
    Array_ = AicpuTransArrayValueInfo{};
    S_ = WireTlvField<std::string, true>{};
    I_ = WireTlvField<int64_t, true>{};
    F_ = WireTlvField<float, true>{};
    B_ = WireTlvField<bool, true>{};
    Type_ = WireTlvField<int32_t, true>{};
    Shape_ = WireTlvRecordField<AicpuTransTensorShapeInfo>{};
    Tensor_ = WireTlvRecordField<AicpuTransTensorInfo>{};
    ListListInt_ = WireTlvRecordField<AicpuTransListListIntInfo>{};
  }

  AicpuTransArrayValueInfo Array_;
  WireTlvField<std::string, true> S_;
  WireTlvField<int64_t, true> I_;
  WireTlvField<float, true> F_;
  WireTlvField<bool, true> B_;
  WireTlvField<int32_t, true> Type_;
  WireTlvRecordField<AicpuTransTensorShapeInfo> Shape_;
  WireTlvRecordField<AicpuTransTensorInfo> Tensor_;
  WireTlvRecordField<AicpuTransListListIntInfo> ListListInt_;
  Case case_ = Case::kNone;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kVS), S_);
    visitor.VisitMember(ToTag(AicpuTransTag::kVI), I_);
    visitor.VisitMember(ToTag(AicpuTransTag::kVF), F_);
    visitor.VisitMember(ToTag(AicpuTransTag::kVB), B_);
    visitor.VisitMember(ToTag(AicpuTransTag::kVType), Type_);
    visitor.VisitMember(ToTag(AicpuTransTag::kVShape), Shape_);
    visitor.VisitMember(ToTag(AicpuTransTag::kVTensor), Tensor_);
    visitor.VisitMember(ToTag(AicpuTransTag::kVListListInt), ListListInt_);
    // v3：array 字段平铺（0x0401 包装层退役）
    Array_.RegisterArrayMembers(visitor);
  }
};

class AicpuTransAttrEntryInfo {
 public:
  // v5 map 容器（WireTlvMap）条目锚点：容器内必现 key 帧划界，K-only 合法（空值 attr）
  static constexpr uint16_t kWireMapKeyTag = ToTag(AicpuTransTag::kAttrKey);
  void SetKey(const std::string &value) {
    wire::SetWireTlvField(Key_, value);
  }
  const std::string &GetKey() const {
    return wire::GetWireTlvField(Key_);
  }
  void SetValue(const AicpuTransAttrValueInfo &value) {
    Value_ = value;
    value_set_ = true;
  }
  const AicpuTransAttrValueInfo &GetValue() const {
    return Value_;
  }
  bool HasValue() const {
    return value_set_;
  }

  // 帧级解码入口（v5：map 容器化后 entry 不再独立成帧——原整记录钩子改造为单帧分发，
  // 由框架 WireTlvMap 容器内逐帧调用，经 HasDecodeFrameMember 分派）：
  //   - kAttrKey → Key_；0x0402~0x0409 / 0x0501~0x0507 → Value_ 对应分支（oneof 合并规则在 DecodeValueFrame）
  //   - 0x1002 / 0x0401 为退役包装层，显式拒绝；已知他层标签 → kInvalidFormat；未知标签跳过（前向兼容）
  AicpuTransStatus DecodeFrame(const uint16_t tag, const uint8_t *payload, const size_t payload_size) {
    if (tag == ToTag(AicpuTransTag::kAttrKey)) {
      wire::WireTlvDecoder<AicpuWireSchema> decoder(tag, payload, payload_size);
      decoder.VisitMember(tag, Key_);
      return decoder.status;
    }
    if (AicpuTransAttrValueInfo::TagToBranch(tag) != AicpuTransAttrValueInfo::Case::kNone) {
      const AicpuTransStatus status = Value_.DecodeValueFrame(tag, payload, payload_size);
      if (status == AicpuTransStatus::kOk) {
        value_set_ = true;
      }
      return status;
    }
    if ((tag == ToTag(AicpuTransTag::kAttrValueField)) || (tag == ToTag(AicpuTransTag::kVArray))) {
      return AicpuTransStatus::kInvalidFormat;
    }
    if (AicpuWireSchema::IsKnownTag(tag)) {
      return AicpuTransStatus::kInvalidFormat;
    }
    return AicpuTransStatus::kOk;
  }

 private:
  WireTlvField<std::string, true> Key_;
  AicpuTransAttrValueInfo Value_;
  bool value_set_ = false;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kAttrKey), Key_);
    // v3：值分支字段（0x0402~0x0409 与 0x0501~0x0507）平铺直挂本记录，0x1002 包装层退役
    Value_.RegisterValueMembers(visitor);
  }
};

}  // namespace aicpu_trans
}  // namespace ge

#endif  // AICPU_ENGINE_TRANSPORT_INFO_ATTR_H_
