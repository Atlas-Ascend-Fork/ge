/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 自研通路（cpu_engine）参数传输的 WireTLV **schema**：本文件只承载协议身份（magic/version）、
// tag 注册表与 aicpuops 域数据模型（NodeDef/Tensor/TensorShape/AttrValue/ArrayValue/ListListInt/DynamicIdx）。
// 线格式机制（帧切分、varint/zigzag/浮点位模式原语、presence、oneof/map 语义支撑）在通用框架
// `framework/common/wire/wire_tlv.h` 中；本 schema 不依赖 protobuf 生成类。
//
// 与 aicpuops proto（cpu_node_def.proto 等，proto3）的语义对应关系：
//   - plain 标量/string       → WireTlvField<T>（implicit presence：值等于默认值不上线）
//   - 单值 message 字段       → WireTlvRecordField<T>（天然 presence：Set 过即上线，空 message 也写）
//   - repeated/map            → 集合（每个元素一条记录帧，tag 为集合标签）；map 解码按 key upsert（后写覆盖）
//   - AttrValue.oneof value   → 显式 presence 分支 + case 状态：Set 过即上线（默认值也写）；
//     解码对齐 protobuf oneof 合并规则：不同分支后者生效并清空前分支；同分支标量后值覆盖、
//     分支显式设置 0/false/空串仍保留 case。**v4 差异**：同分支 message 重复帧由 v2/v3 的
//     repeated 子字段拼接（protobuf merge）收敛为末帧整体替换——生产端 SetValue 为 ClearBranches
//     后全量 Set，该形态仅手工拼接码流可产生
//
// tag 编号规则（沿用 DumpWire 惯例）：0x00xx 为记录/集合标签空间；0xLLnn 为字段标签，LL 取引入该
// 记录的标签低字节。其中 kTensorShape~kListInt（0x0002~0x0007）为记录类型标签，仅作层级校验保留值
// （这些记录类型只经字段标签/集合标签嵌套引用，自身标签不直接上线）。
#ifndef AICPU_ENGINE_TRANSPORT_INFO_H_
#define AICPU_ENGINE_TRANSPORT_INFO_H_

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "aicpu_param_format.h"
#include "framework/common/wire/wire_tlv.h"

namespace ge {
namespace aicpu_trans {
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

class AicpuTransTensorShapeInfo {
 public:
  void SetDims(const std::vector<int64_t> &value) {
    wire::SetWireTlvField(Dims_, value);
  }
  const std::vector<int64_t> &GetDims() const {
    return wire::GetWireTlvField(Dims_);
  }
  void SetUnknownRank(const bool value) {
    wire::SetWireTlvField(UnknownRank_, value);
  }
  bool GetUnknownRank() const {
    return wire::GetWireTlvField(UnknownRank_);
  }
  void SetDataFormat(const int32_t value) {
    wire::SetWireTlvField(DataFormat_, value);
  }
  int32_t GetDataFormat() const {
    return wire::GetWireTlvField(DataFormat_);
  }

 private:
  WireTlvField<std::vector<int64_t>> Dims_;
  WireTlvField<bool> UnknownRank_;
  WireTlvField<int32_t> DataFormat_;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kDims), Dims_);
    visitor.VisitMember(ToTag(AicpuTransTag::kUnknownRank), UnknownRank_);
    visitor.VisitMember(ToTag(AicpuTransTag::kDataFormat), DataFormat_);
  }
};

class AicpuTransTensorInfo {
 public:
  void SetTensorShape(const AicpuTransTensorShapeInfo &value) {
    wire::SetWireTlvRecordField(TensorShape_, value);
  }
  const AicpuTransTensorShapeInfo &GetTensorShape() const {
    return wire::GetWireTlvRecordField(TensorShape_);
  }
  bool HasTensorShape() const {
    return wire::HasWireTlvRecordField(TensorShape_);
  }
  void SetTensorType(const int32_t value) {
    wire::SetWireTlvField(TensorType_, value);
  }
  int32_t GetTensorType() const {
    return wire::GetWireTlvField(TensorType_);
  }
  void SetMemDevice(const std::string &value) {
    wire::SetWireTlvField(MemDevice_, value);
  }
  const std::string &GetMemDevice() const {
    return wire::GetWireTlvField(MemDevice_);
  }
  void SetName(const std::string &value) {
    wire::SetWireTlvField(Name_, value);
  }
  const std::string &GetName() const {
    return wire::GetWireTlvField(Name_);
  }
  void SetDataPtr(const uint64_t value) {
    wire::SetWireTlvField(DataPtr_, value);
  }
  uint64_t GetDataPtr() const {
    return wire::GetWireTlvField(DataPtr_);
  }
  void SetDataSize(const uint64_t value) {
    wire::SetWireTlvField(DataSize_, value);
  }
  uint64_t GetDataSize() const {
    return wire::GetWireTlvField(DataSize_);
  }

 private:
  WireTlvRecordField<AicpuTransTensorShapeInfo> TensorShape_;
  WireTlvField<int32_t> TensorType_;
  WireTlvField<std::string> MemDevice_;
  WireTlvField<std::string> Name_;
  WireTlvField<uint64_t> DataPtr_;
  WireTlvField<uint64_t> DataSize_;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kTensorShapeField), TensorShape_);
    visitor.VisitMember(ToTag(AicpuTransTag::kTensorType), TensorType_);
    visitor.VisitMember(ToTag(AicpuTransTag::kMemDevice), MemDevice_);
    visitor.VisitMember(ToTag(AicpuTransTag::kTensorName), Name_);
    visitor.VisitMember(ToTag(AicpuTransTag::kDataPtr), DataPtr_);
    visitor.VisitMember(ToTag(AicpuTransTag::kDataSize), DataSize_);
  }
};

class AicpuTransAttrValueInfo;

class AicpuTransArrayValueInfo {
 public:
  void SetSList(const std::vector<std::string> &value) {
    wire::SetWireTlvField(SList_, value);
  }
  const std::vector<std::string> &GetSList() const {
    return wire::GetWireTlvField(SList_);
  }
  void SetIList(const std::vector<int64_t> &value) {
    wire::SetWireTlvField(IList_, value);
  }
  const std::vector<int64_t> &GetIList() const {
    return wire::GetWireTlvField(IList_);
  }
  void SetFList(const std::vector<float> &value) {
    wire::SetWireTlvField(FList_, value);
  }
  const std::vector<float> &GetFList() const {
    return wire::GetWireTlvField(FList_);
  }
  void SetBList(const std::vector<bool> &value) {
    wire::SetWireTlvField(BList_, value);
  }
  const std::vector<bool> &GetBList() const {
    return wire::GetWireTlvField(BList_);
  }
  void SetTypeList(const std::vector<int32_t> &value) {
    wire::SetWireTlvField(TypeList_, value);
  }
  const std::vector<int32_t> &GetTypeList() const {
    return wire::GetWireTlvField(TypeList_);
  }
  AicpuTransTensorShapeInfo &AddShapeList() {
    return wire::AddWireTlvItem(ShapeList_);
  }
  size_t GetShapeListCount() const {
    return wire::GetWireTlvItemCount(ShapeList_);
  }
  AicpuTransStatus GetShapeList(const size_t index, const AicpuTransTensorShapeInfo *&value) const {
    return wire::GetWireTlvItem(ShapeList_, index, value);
  }
  AicpuTransTensorInfo &AddTensorList() {
    return wire::AddWireTlvItem(TensorList_);
  }
  size_t GetTensorListCount() const {
    return wire::GetWireTlvItemCount(TensorList_);
  }
  AicpuTransStatus GetTensorList(const size_t index, const AicpuTransTensorInfo *&value) const {
    return wire::GetWireTlvItem(TensorList_, index, value);
  }

  // 任一列表字段已显式标记（标量列表 present 或记录项列表非空）——供「array 分支已设」判定
  bool HasAnyListMarked() const {
    return SList_.present || IList_.present || FList_.present || BList_.present || TypeList_.present ||
           !ShapeList_.empty() || !TensorList_.empty();
  }

  // 全空兜底：显式 Set 过的空列表也上线（count=0 帧），作为「kArray 分支已设但全空」的规范分支标记
  void MarkDefaultBranch() {
    wire::SetWireTlvField(SList_, std::vector<std::string>{});
  }

  // 平铺注册表：v3 起 ArrayValue 的 7 个字段直挂 AttrEntry 记录（0x0401 包装层已退役）
  template <typename Visitor>
  void RegisterArrayMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kASList), SList_);
    visitor.VisitMember(ToTag(AicpuTransTag::kAIList), IList_);
    visitor.VisitMember(ToTag(AicpuTransTag::kAFList), FList_);
    visitor.VisitMember(ToTag(AicpuTransTag::kBList), BList_);
    visitor.VisitMember(ToTag(AicpuTransTag::kATypeList), TypeList_);
    visitor.VisitMember(ToTag(AicpuTransTag::kAShapeList), ShapeList_);
    visitor.VisitMember(ToTag(AicpuTransTag::kATensorList), TensorList_);
  }

 private:
  // 显式 presence（第二模板参 true）：Set 过即上线（空列表也写 count=0 帧），保住「array 分支已设」语义
  WireTlvField<std::vector<std::string>, true> SList_;
  WireTlvField<std::vector<int64_t>, true> IList_;
  WireTlvField<std::vector<float>, true> FList_;
  WireTlvField<std::vector<bool>, true> BList_;
  WireTlvField<std::vector<int32_t>, true> TypeList_;
  // 记录项列表保持隐式 presence（非空即 presence）：对齐 proto3 repeated——空 repeated ≡ 未设，无信息需保真
  std::vector<AicpuTransTensorShapeInfo> ShapeList_;
  std::vector<AicpuTransTensorInfo> TensorList_;
};

class AicpuTransListIntInfo {
 public:
  void SetListI(const std::vector<int64_t> &value) {
    wire::SetWireTlvField(ListI_, value);
  }
  const std::vector<int64_t> &GetListI() const {
    return wire::GetWireTlvField(ListI_);
  }

 private:
  WireTlvField<std::vector<int64_t>> ListI_;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kListI), ListI_);
  }
};

class AicpuTransListListIntInfo {
 public:
  AicpuTransListIntInfo &AddListInt() {
    return wire::AddWireTlvItem(ListInt_);
  }
  size_t GetListIntCount() const {
    return wire::GetWireTlvItemCount(ListInt_);
  }
  AicpuTransStatus GetListInt(const size_t index, const AicpuTransListIntInfo *&value) const {
    return wire::GetWireTlvItem(ListInt_, index, value);
  }

 private:
  std::vector<AicpuTransListIntInfo> ListInt_;
  friend struct aicpu_wire_detail::MemberRegHelper;
  template <typename Visitor>
  void RegisterMembers(Visitor &visitor) {
    visitor.VisitMember(ToTag(AicpuTransTag::kListIntItem), ListInt_);
  }
};

// 对齐 aicpuops::AttrValue 的 oneof value：分支为显式 presence，Set 过即上线（0/false/空串也写）；
// Set 语义对齐 protobuf oneof：设置某分支清空其余分支。解码对齐 protobuf 合并规则（见文件头注释）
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
  const std::string &GetS() const {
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

// 顶层文档对象：公共头（恰 1 条 NODE_DEF 顶层记录）+ 序列化/反序列化/尺寸测量共用同一字段遍历表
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
