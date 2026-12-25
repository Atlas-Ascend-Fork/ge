/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 自研通路的列表值数据模型。
// AicpuTransArrayValueInfo 表示 AttrValue 中的字符串、整数、浮点、布尔、类型、
// 形状和 Tensor 列表。AicpuTransListIntInfo 和 AicpuTransListListIntInfo 表示
// 整数列表及整数列表的列表。StableListItem 用于保持列表元素地址稳定。
//
#ifndef AICPU_ENGINE_TRANSPORT_INFO_VALUE_H_
#define AICPU_ENGINE_TRANSPORT_INFO_VALUE_H_
#include <memory>
#include <string>
#include <vector>
#include "aicpu_transport_info_tensor.h"

namespace ge {
namespace aicpu_trans {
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
}  // namespace aicpu_trans
}  // namespace ge

#endif  // AICPU_ENGINE_TRANSPORT_INFO_VALUE_H_
