/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

// AICPU 自研通路的 Tensor 数据模型。
// AicpuTransTensorShapeInfo 表示 Tensor 的维度、未知 rank 和数据格式。
// AicpuTransTensorInfo 表示 Tensor 的形状、类型、设备、名称、数据地址和数据大小。
//
#ifndef AICPU_ENGINE_TRANSPORT_INFO_TENSOR_H_
#define AICPU_ENGINE_TRANSPORT_INFO_TENSOR_H_
#include <cstdint>
#include <string>
#include <vector>
#include "aicpu_transport_info_schema.h"

namespace ge {
namespace aicpu_trans {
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

}  // namespace aicpu_trans
}  // namespace ge

#endif  // AICPU_ENGINE_TRANSPORT_INFO_TENSOR_H_
