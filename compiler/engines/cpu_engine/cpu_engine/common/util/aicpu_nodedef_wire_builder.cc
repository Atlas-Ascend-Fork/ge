/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "aicpu_nodedef_wire_builder.h"

#include <cstdlib>
#include <cstring>
#include <string>
#include <securec.h>

#include "aicpu_param_format.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/ge_local_context.h"
#include "util/constant.h"
#include "util/util.h"
#include "util/aicpu_log.h"
#include "common/sgt_slice_type.h"

using namespace std;

namespace aicpu {
namespace {
using TransAttrValue = ge::aicpu_trans::AicpuTransAttrValueInfo;
using TransNodeDef = ge::aicpu_trans::AicpuTransNodeDefInfo;
using TransTensor = ge::aicpu_trans::AicpuTransTensorInfo;
using TransTensorShape = ge::aicpu_trans::AicpuTransTensorShapeInfo;

// 与 cpu_engine_util.cc 的 SetValueTypeXxx 系列逐一对应的 TLV 版本：取值逻辑相同，
// 填充目标由 aicpuops::AttrValue 换为独立协议对象树的 AttrValue 分支
ge::Status SetValueTypeStringWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                  TransAttrValue &attr_value) {
  const string *string_value = ge::AttrUtils::GetStr(op_desc_ptr, attr_name);
  CHECK_RES_BOOL((string_value != nullptr), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetStr function failed to get"
                                            " attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  attr_value.SetS(*string_value);
  return ge::SUCCESS;
}

ge::Status SetValueTypeFloatWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                 TransAttrValue &attr_value) {
  float float_value = 0.0;
  CHECK_RES_BOOL(ge::AttrUtils::GetFloat(op_desc_ptr, attr_name, float_value), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetFloat function failed to get"
                                            " attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  attr_value.SetF(float_value);
  return ge::SUCCESS;
}

ge::Status SetValueTypeBoolWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                TransAttrValue &attr_value) {
  bool bool_value = false;
  CHECK_RES_BOOL(ge::AttrUtils::GetBool(op_desc_ptr, attr_name, bool_value), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetBool function failed to get"
                                            " attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  attr_value.SetB(bool_value);
  return ge::SUCCESS;
}

ge::Status SetValueTypeIntWire(const ge::OpDescPtr &op_desc_ptr, const string &attr_name, TransAttrValue &attr_value) {
  int64_t int_value = 0;
  CHECK_RES_BOOL(ge::AttrUtils::GetInt(op_desc_ptr, attr_name, int_value), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetInt function failed to get"
                                            " attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  attr_value.SetI(int_value);
  return ge::SUCCESS;
}

ge::Status SetValueTypeListFloatWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                     TransAttrValue &attr_value) {
  std::vector<float> float_list;
  CHECK_RES_BOOL(ge::AttrUtils::GetListFloat(op_desc_ptr, attr_name, float_list), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetListFloat function failed"
                                            " to get attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  ge::aicpu_trans::AicpuTransArrayValueInfo array;
  array.SetFList(float_list);
  attr_value.SetArray(array);
  return ge::SUCCESS;
}

ge::Status SetValueTypeAicpuTensorWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                       TransAttrValue &attr_value) {
  ge::ConstGeTensorPtr ge_tensor;
  CHECK_RES_BOOL(ge::AttrUtils::GetTensor(op_desc_ptr, attr_name, ge_tensor), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetTensor function failed"
                                            " to get attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  AICPU_CHECK_NOTNULL(ge_tensor)

  // 对齐 PB 版语义：tensor 属性仅携带 tensor_type 与 shape，不携带 data_ptr/data_size/mem_device/name
  TransTensor trans_tensor;
  trans_tensor.SetTensorType(static_cast<int32_t>(ge_tensor->GetTensorDesc().GetDataType()));
  TransTensorShape trans_shape;
  trans_shape.SetDims(ge_tensor->GetTensorDesc().GetShape().GetDims());
  trans_tensor.SetTensorShape(trans_shape);
  attr_value.SetTensor(trans_tensor);
  return ge::SUCCESS;
}

ge::Status SetValueTypeAicpuDataTypeWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                         TransAttrValue &attr_value) {
  ge::DataType ge_type;
  CHECK_RES_BOOL(ge::AttrUtils::GetDataType(op_desc_ptr, attr_name, ge_type), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetDataType function failed"
                                            " to get attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  attr_value.SetType(static_cast<int32_t>(ge_type));
  return ge::SUCCESS;
}

ge::Status SetValueTypeListAicpuShapeWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                          TransAttrValue &attr_value) {
  std::vector<std::vector<int64_t>> shape_value;
  CHECK_RES_BOOL(ge::AttrUtils::GetListListInt(op_desc_ptr, attr_name, shape_value), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetListListInt function"
                                            " failed to get attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))

  ge::aicpu_trans::AicpuTransArrayValueInfo array;
  for (const vector<int64_t> &shape : shape_value) {
    for (const int64_t &dim : shape) {
      AICPU_IF_BOOL_EXEC((dim < 0), AICPUE_LOGW("The dim [%ld] in shape is less than 0.", dim);
                         return ErrorCode::DATA_TYPE_UNDEFILED)
    }
    array.AddShapeList().SetDims(shape);
  }
  attr_value.SetArray(array);
  return ge::SUCCESS;
}

ge::Status SetValueTypeListAicpuDataTypeWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                             TransAttrValue &attr_value) {
  std::vector<ge::DataType> ge_type_list;
  CHECK_RES_BOOL(ge::AttrUtils::GetListDataType(op_desc_ptr, attr_name, ge_type_list), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetListDataType function"
                                            " failed to get attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  std::vector<int32_t> type_list;
  type_list.reserve(ge_type_list.size());
  for (const ge::DataType &ge_type : ge_type_list) {
    type_list.push_back(static_cast<int32_t>(ge_type));
  }
  ge::aicpu_trans::AicpuTransArrayValueInfo array;
  array.SetTypeList(type_list);
  attr_value.SetArray(array);
  return ge::SUCCESS;
}

ge::Status SetValueTypeListIntWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                   TransAttrValue &attr_value) {
  std::vector<int64_t> list_int_value;
  CHECK_RES_BOOL(ge::AttrUtils::GetListInt(op_desc_ptr, attr_name, list_int_value), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetListInt function failed"
                                            " to get attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  ge::aicpu_trans::AicpuTransArrayValueInfo array;
  array.SetIList(list_int_value);
  attr_value.SetArray(array);
  return ge::SUCCESS;
}

ge::Status SetValueTypeListStringWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                      TransAttrValue &attr_value) {
  std::vector<std::string> list_string_value;
  CHECK_RES_BOOL(ge::AttrUtils::GetListStr(op_desc_ptr, attr_name, list_string_value), ErrorCode::DATA_TYPE_UNDEFILED,
                 AICPU_REPORT_INNER_ERR_MSG("Call ge::AttrUtils::GetListStr function failed"
                                            " to get attr[%s], op[%s].",
                                            attr_name.c_str(), op_desc_ptr->GetName().c_str()))
  ge::aicpu_trans::AicpuTransArrayValueInfo array;
  array.SetSList(list_string_value);
  attr_value.SetArray(array);
  return ge::SUCCESS;
}

ge::Status GetAttrValueFromGeWire(const ge::OpDescPtr &op_desc_ptr, const std::string &attr_name,
                                  const ge::GeAttrValue::ValueType ge_value_type, TransAttrValue &attr_value) {
  switch (ge_value_type) {
    case ge::GeAttrValue::ValueType::VT_STRING:
      return SetValueTypeStringWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_FLOAT:
      return SetValueTypeFloatWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_BOOL:
      return SetValueTypeBoolWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_INT:
      return SetValueTypeIntWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_TENSOR:
      return SetValueTypeAicpuTensorWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_DATA_TYPE:
      return SetValueTypeAicpuDataTypeWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_LIST_FLOAT:
      return SetValueTypeListFloatWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_LIST_LIST_INT:
      return SetValueTypeListAicpuShapeWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_LIST_DATA_TYPE:
      return SetValueTypeListAicpuDataTypeWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_LIST_INT:
      return SetValueTypeListIntWire(op_desc_ptr, attr_name, attr_value);
    case ge::GeAttrValue::ValueType::VT_LIST_STRING:
      return SetValueTypeListStringWire(op_desc_ptr, attr_name, attr_value);
    default:
      AICPUE_LOGW("op [%s] currently cannot support attr value type [%d].", op_desc_ptr->GetType().c_str(),
                  ge_value_type);
      return ge::SUCCESS;  // 与 PB 一致，保留属性名，值未设置。
  }
}

ge::Status FillAttrOfAicpuNodeDefWire(const ge::OpDescPtr &op_desc_ptr, TransNodeDef &node_def) {
  auto attrs_map = op_desc_ptr->GetAllAttrs();
  for (auto iter = attrs_map.cbegin(); iter != attrs_map.cend(); ++iter) {
    const std::string &attr_name = iter->first;
    TransAttrValue attr_value;
    const ge::GeAttrValue::ValueType ge_value_type = (iter->second).GetValueType();
    if (GetAttrValueFromGeWire(op_desc_ptr, attr_name, ge_value_type, attr_value) != ge::SUCCESS) {
      AICPUE_LOGW("GetAttrValueFromGeWire attr_name[%s] for op[%s] failed.", attr_name.c_str(),
                  op_desc_ptr->GetType().c_str());
      continue;
    }
    auto &entry = node_def.AddAttr();
    entry.SetKey(attr_name);
    entry.SetValue(attr_value);
  }
  return ge::SUCCESS;
}

ge::Status FillOutputTensorOfAicpuNodeDefWire(const ge::OpDescPtr &op_desc_ptr, const bool is_unknow_shape,
                                              TransNodeDef &node_def) {
  size_t output_size = op_desc_ptr->GetOutputsSize();
  for (size_t i = 0; i < output_size; ++i) {
    const auto output_desc = op_desc_ptr->GetOutputDescPtr(i);
    AICPU_CHECK_NOTNULL(output_desc)
    auto &output_tensor = node_def.AddOutput();
    TransTensorShape trans_shape;
    trans_shape.SetDims(output_desc->GetShape().GetDims());
    trans_shape.SetDataFormat(static_cast<int32_t>(output_desc->GetFormat()));
    trans_shape.SetUnknownRank(is_unknow_shape);
    output_tensor.SetTensorShape(trans_shape);
    output_tensor.SetTensorType(static_cast<int32_t>(output_desc->GetDataType()));
  }
  return ge::SUCCESS;
}

}  // namespace

ge::Status BuildAicpuNodeDefWire(const ge::OpDescPtr &op_desc_ptr, TransNodeDef &node_def) {
  node_def.SetOp(op_desc_ptr->GetType());

  bool is_unknow_shape = false;
  bool optional_input_placeholder = false;
  if (ge::AttrUtils::HasAttr(op_desc_ptr, ge::ATTR_NAME_UNKNOWN_SHAPE_TYPE)) {
    is_unknow_shape = true;
  }
  (void)ge::AttrUtils::GetBool(op_desc_ptr, kOptionalInputPlaceholder, optional_input_placeholder);

  size_t all_input_size = op_desc_ptr->GetAllInputsSize();
  for (size_t i = 0; i < all_input_size; ++i) {
    auto input_desc = op_desc_ptr->GetInputDescPtr(i);
    if ((input_desc == nullptr) && (!optional_input_placeholder)) {
      AICPUE_LOGI("Node %s has optional input %zu", op_desc_ptr->GetNamePtr(), i);
      continue;
    }
    auto &input_tensor = node_def.AddInput();
    AICPUE_LOGD("Node %s add input index %zu to node_def.", op_desc_ptr->GetNamePtr(), i);
    if (input_desc == nullptr) {
      input_tensor.SetTensorShape(TransTensorShape{});
      AICPUE_LOGI("Node %s has optional input %zu", op_desc_ptr->GetNamePtr(), i);
      continue;
    }
    TransTensorShape trans_shape;
    trans_shape.SetDims(input_desc->GetShape().GetDims());
    trans_shape.SetDataFormat(static_cast<int32_t>(input_desc->GetFormat()));
    trans_shape.SetUnknownRank(is_unknow_shape);
    input_tensor.SetTensorShape(trans_shape);
    input_tensor.SetTensorType(static_cast<int32_t>(input_desc->GetDataType()));
    input_tensor.SetName(op_desc_ptr->GetInputNameByIndex(static_cast<uint32_t>(i)));
  }

  AICPU_CHECK_RES(FillOutputTensorOfAicpuNodeDefWire(op_desc_ptr, is_unknow_shape, node_def))
  return FillAttrOfAicpuNodeDefWire(op_desc_ptr, node_def);
}

ge::Status InsertAicpuNodeDefWireToOp(const ge::OpDescPtr &op_desc_ptr, const TransNodeDef &node_def,
                                      const std::string &attr_name) {
  ge::aicpu_trans::AicpuNodeDefTransport transport;
  // 独立协议对象树为值语义，此处以拷贝进入顶层文档对象后序列化（与 PB 路径 ByteSize+流写出的
  // 内存量级一致，且编码/测量共用同一字段遍历表）
  transport.MutableNodeDef() = node_def;
  std::vector<uint8_t> encoded;
  const auto status = transport.Serialize(encoded);
  if (status != ge::aicpu_trans::AicpuTransStatus::kOk) {
    AICPU_REPORT_INNER_ERR_MSG("Serialize TLV node def failed, status[%u], op[%s].", static_cast<uint32_t>(status),
                               op_desc_ptr->GetName().c_str());
    return CREATE_NODEDEF_FAILED;
  }

  ge::Buffer buffer(encoded.size());
  AICPU_CHECK_NOTNULL(buffer.GetData())
  AICPUE_LOGI("NodeDef serialized as TLV, payload_len[%zu], op[%s].", encoded.size(), op_desc_ptr->GetName().c_str());
  errno_t sec_ret = memcpy_s(buffer.GetData(), buffer.GetSize(), encoded.data(), encoded.size());
  AICPU_CHECK_FALSE_EXEC(
      (sec_ret == EOK), AICPU_REPORT_INNER_ERR_MSG("Copy TLV node def failed, op[%s].", op_desc_ptr->GetName().c_str());
      return CREATE_NODEDEF_FAILED)
  if (!(ge::AttrUtils::SetZeroCopyBytes(op_desc_ptr, attr_name, std::move(buffer)))) {
    AICPU_REPORT_INNER_ERR_MSG("Failed to call SetZeroCopyBytes to set TLV node def, op[%s].",
                               op_desc_ptr->GetName().c_str());
    return CREATE_NODEDEF_FAILED;
  }
  return ge::SUCCESS;
}

namespace {
bool GetAicpuParamFormatFromEnv(ge::AicpuParamFormat &format) {
  constexpr char kFormatEnv[] = "AICPU_PARAM_TLV";
  const char *value = std::getenv(kFormatEnv);
  if (value == nullptr) {
    return false;
  }
  if (std::strcmp(value, "tlv") == 0) {
    format = ge::AicpuParamFormat::kTlv;
  } else if (std::strcmp(value, "pb") == 0) {
    format = ge::AicpuParamFormat::kProtobuf;
  } else {
    AICPUE_LOGI("Ignoring unsupported [%s] value [%s].", kFormatEnv, value);
    return false;
  }
  AICPUE_LOGI("Using [%s]=[%s] for AiCPU NodeDef format.", kFormatEnv, value);
  return true;
}

ge::AicpuParamFormat GetAicpuParamFormatFromOptions() {
  static const std::string kOfflineModeOption = "ge.offlineMode";
  static const std::string kModelFormatOption = "ge.modelFormat";
  static const std::string kModelFormatTlv = "7";
  auto &context = ge::GetThreadLocalContext();
  std::string value;
  if (context.GetOption(kOfflineModeOption, value) != ge::GRAPH_SUCCESS &&
      context.GetOption(kModelFormatOption, value) != ge::GRAPH_SUCCESS) {
    AICPUE_LOGI("Neither [%s] nor [%s] is set. Using PB for AiCPU NodeDef.", kOfflineModeOption.c_str(),
                kModelFormatOption.c_str());
    return ge::AicpuParamFormat::kProtobuf;
  }
  const bool use_tlv = value == kModelFormatTlv;
  AICPUE_LOGI("AiCPU NodeDef context option value [%s]. Using %s.", value.c_str(), use_tlv ? "TLV" : "PB");
  return use_tlv ? ge::AicpuParamFormat::kTlv : ge::AicpuParamFormat::kProtobuf;
}

ge::AicpuParamFormat GetAicpuParamFormatFromContext() {
  auto format = ge::AicpuParamFormat::kProtobuf;
  if (GetAicpuParamFormatFromEnv(format)) {
    return format;
  }
  return GetAicpuParamFormatFromOptions();
}
}  // namespace

ge::Status BuildAndInsertAicpuNodeDef(const ge::OpDescPtr &op_desc_ptr) {
  const auto format = GetAicpuParamFormatFromContext();
  if (format == ge::AicpuParamFormat::kTlv) {
    AICPUE_LOGI("Building AiCPU NodeDef as TLV, op[%s].", op_desc_ptr->GetNamePtr());
    TransNodeDef node_def;
    AICPU_CHECK_RES_WITH_LOG(BuildAicpuNodeDefWire(op_desc_ptr, node_def),
                             "Call BuildAicpuNodeDefWire function failed, op[%s].", op_desc_ptr->GetNamePtr())

    return InsertAicpuNodeDefWireToOp(op_desc_ptr, node_def, kCustomizedOpDef);
  }

  AICPUE_LOGI("Building AiCPU NodeDef as PB, op[%s].", op_desc_ptr->GetNamePtr());
  aicpuops::NodeDef node_def;
  {
    AICPU_CHECK_RES_WITH_LOG(BuildAicpuNodeDef(op_desc_ptr, node_def),
                             "Call BuildAicpuNodeDef function failed, op[%s].", op_desc_ptr->GetName().c_str())
  }
  return InsertAicpuNodeDefToOp(op_desc_ptr, node_def, kCustomizedOpDef);
}

}  // namespace aicpu
