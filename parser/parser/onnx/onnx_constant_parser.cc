/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "onnx_constant_parser.h"
#include <cinttypes>
#include <map>
#include <vector>
#include "parser/common/acl_graph_parser_util.h"

#include "framework/omg/parser/parser_inner_ctx.h"
#include "graph/ge_tensor.h"
#include "graph/utils/tensor_adapter.h"
#include "parser/common/op_parser_factory.h"
#include "parser/onnx/onnx_util.h"
#include "base/err_msg.h"

using domi::ONNX;
using ge::onnx::NodeProto;
using ge::onnx::TensorProto;
using GeShape = ge::GeShape;
using GeTensorDesc = ge::GeTensorDesc;
using namespace ge::parser;

namespace ge {
namespace {
const char *kConstant = "Const";
const char *const kAttrNameValueFloat = "value_float";
const char *const kAttrNameValueFloats = "value_floats";
const char *const kAttrNameValueInt = "value_int";
const char *const kAttrNameValueInts = "value_ints";
const char *const kAttrNameValueString = "value_string";
const char *const kAttrNameValueStrings = "value_strings";
const char *const kAttrNameSparseValue = "sparse_value";

// ONNX Constant(opset >= 12) accepts scalar/list attributes besides "value".
// Convert them into an equivalent TensorProto so the following conversion path stays unchanged.
Status BuildTensorProtoFromValueAttr(const ge::onnx::AttributeProto &attr, ge::onnx::TensorProto &tensor_proto) {
  const std::string attr_name = attr.name();
  if (attr_name == kAttrNameValueFloat) {
    tensor_proto.set_data_type(OnnxDataType::FLOAT);
    tensor_proto.add_float_data(attr.f());
  } else if (attr_name == kAttrNameValueFloats) {
    tensor_proto.set_data_type(OnnxDataType::FLOAT);
    tensor_proto.add_dims(attr.floats_size());
    for (int32_t i = 0; i < attr.floats_size(); ++i) {
      tensor_proto.add_float_data(attr.floats(i));
    }
  } else if (attr_name == kAttrNameValueInt) {
    tensor_proto.set_data_type(OnnxDataType::INT64);
    tensor_proto.add_int64_data(attr.i());
  } else if (attr_name == kAttrNameValueInts) {
    tensor_proto.set_data_type(OnnxDataType::INT64);
    tensor_proto.add_dims(attr.ints_size());
    for (int32_t i = 0; i < attr.ints_size(); ++i) {
      tensor_proto.add_int64_data(attr.ints(i));
    }
  } else if (attr_name == kAttrNameValueString) {
    tensor_proto.set_data_type(OnnxDataType::STRING);
    tensor_proto.add_string_data(attr.s());
  } else if (attr_name == kAttrNameValueStrings) {
    tensor_proto.set_data_type(OnnxDataType::STRING);
    tensor_proto.add_dims(attr.strings_size());
    for (int32_t i = 0; i < attr.strings_size(); ++i) {
      tensor_proto.add_string_data(attr.strings(i));
    }
  } else {
    return FAILED;
  }
  return SUCCESS;
}
}  // namespace
Status OnnxConstantParser::ParseConvertData(const ge::onnx::TensorProto &tensor_proto, ge::Tensor &tensor, int count) {
  int64_t data_type = tensor_proto.data_type();
  if (ge::OnnxUtil::ConvertOnnxDataType(data_type) == ge::DataType::DT_UNDEFINED) {
    REPORT_INNER_ERR_MSG("E19999", "data_type %" PRId64 " is not supported.", data_type);
    GELOGE(FAILED, "[Check][Param] data_type %" PRId64 " is not supported.", data_type);
    return FAILED;
  }

  if (count == 0) {
    GELOGI("At least one dim equals zero, result in the count equal to zero.");
    return SUCCESS;
  }

  std::map<uint32_t, int32_t> datatype_val_size_map = {
      // for int32, uint8, int8, uint16, int16, bool, and float16 values
      {OnnxDataType::INT32, tensor_proto.int32_data_size()},
      {OnnxDataType::UINT8, tensor_proto.int32_data_size()},
      {OnnxDataType::INT8, tensor_proto.int32_data_size()},
      {OnnxDataType::UINT16, tensor_proto.int32_data_size()},
      {OnnxDataType::INT16, tensor_proto.int32_data_size()},
      {OnnxDataType::BOOL, tensor_proto.int32_data_size()},
      {OnnxDataType::FLOAT16, tensor_proto.int32_data_size()},
      {OnnxDataType::BFLOAT16, tensor_proto.int32_data_size()},
      // for int64 values
      {OnnxDataType::INT64, tensor_proto.int64_data_size()},
      // for string values
      {OnnxDataType::STRING, tensor_proto.string_data_size()},
      // for float and complex64 values
      {OnnxDataType::FLOAT, tensor_proto.float_data_size()},
      {OnnxDataType::COMPLEX64, tensor_proto.float_data_size()},
      // for double and complex128 values
      {OnnxDataType::DOUBLE, tensor_proto.double_data_size()},
      {OnnxDataType::COMPLEX128, tensor_proto.double_data_size()},
      // for uint64 and uint32 values
      {OnnxDataType::UINT64, tensor_proto.uint64_data_size()},
      {OnnxDataType::UINT32, tensor_proto.uint64_data_size()},
      // for int4 values (packed: 8 int4 per int32)
      {OnnxDataType::INT4, tensor_proto.int32_data_size()},
  };

  int32_t datatype_val_size = 0;
  std::map<uint32_t, int32_t>::const_iterator iter = datatype_val_size_map.find(data_type);
  if (iter != datatype_val_size_map.end()) {
    datatype_val_size = iter->second;
  } else {
    REPORT_INNER_ERR_MSG("E19999", "data_type %" PRId64 " is not supported.", data_type);
    GELOGE(domi::PARAM_INVALID, "[Find][DataType]data_type %" PRId64 " is not supported.", data_type);
    return FAILED;
  }

  // find raw data
  if (datatype_val_size == 0) {
    if (tensor_proto.raw_data().empty()) {
      REPORT_INNER_ERR_MSG("E19999", "tensor_proto has no elements or raw_data");
      GELOGE(domi::PARAM_INVALID, "[Check][Param]tensor_proto has no elements or raw_data");
      return FAILED;
    }

    if (data_type == OnnxDataType::STRING) {
      tensor.SetData(tensor_proto.raw_data().c_str());
    } else {
      const int64_t expected_size =
          ge::GetSizeInBytes(static_cast<int64_t>(count), tensor.GetTensorDesc().GetDataType());
      if ((expected_size > 0) && (tensor_proto.raw_data().size() < static_cast<size_t>(expected_size))) {
        REPORT_INNER_ERR_MSG("E19999", "raw_data size:%zu is less than the size required by shape:%" PRId64 ".",
                             tensor_proto.raw_data().size(), expected_size);
        GELOGE(domi::PARAM_INVALID, "[Check][Param] raw_data size:%zu is less than required:%" PRId64 ".",
               tensor_proto.raw_data().size(), expected_size);
        return FAILED;
      }
      if ((expected_size > 0) && (tensor_proto.raw_data().size() > static_cast<size_t>(expected_size))) {
        GELOGW("raw_data size:%zu is larger than the size required by shape:%" PRId64 ", use as is.",
               tensor_proto.raw_data().size(), expected_size);
      }
      tensor.SetData(PtrToPtr<const char_t, const uint8_t>(tensor_proto.raw_data().c_str()),
                     tensor_proto.raw_data().size());
    }
    GELOGD("Raw data size is : %zu", tensor_proto.raw_data().size());
    return SUCCESS;
  }

  // find _data() elements
  return ParseConvertDataElements(tensor_proto, tensor, count, data_type);
}

Status OnnxConstantParser::ParseConvertDataElements(const ge::onnx::TensorProto &tensor_proto, ge::Tensor &tensor,
                                                    int count, int64_t data_type) {
  Status status = SUCCESS;
  switch (data_type) {
    // for int32, uint8, int8, uint16, int16, bool, and float16 values
    case OnnxDataType::INT32:
    case OnnxDataType::UINT8:
    case OnnxDataType::INT8:
    case OnnxDataType::UINT16:
    case OnnxDataType::INT16:
    case OnnxDataType::BOOL:
    case OnnxDataType::FLOAT16:
    case OnnxDataType::BFLOAT16:
      status = SetTensorData(tensor_proto.int32_data_size(), tensor_proto.int32_data(), count, tensor);
      break;
    // for int64 values
    case OnnxDataType::INT64:
      status = SetTensorData(tensor_proto.int64_data_size(), tensor_proto.int64_data(), count, tensor);
      break;
    // for string values
    case OnnxDataType::STRING: {
      std::vector<AscendString> data;
      for (auto str_data : tensor_proto.string_data()) {
        data.emplace_back(AscendString(str_data.c_str()));
      }
      tensor.SetData(data);
      break;
    }
    // for float and complex64 values
    case OnnxDataType::FLOAT:
      status = SetTensorData(tensor_proto.float_data_size(), tensor_proto.float_data(), count, tensor);
      break;
    case OnnxDataType::COMPLEX64:
      status = SetTensorData(tensor_proto.float_data_size(), tensor_proto.float_data(), tensor_proto.float_data_size(),
                             tensor);
      break;
    // for double and complex128 values
    case OnnxDataType::DOUBLE:
      status = SetTensorData(tensor_proto.double_data_size(), tensor_proto.double_data(), count, tensor);
      break;
    case OnnxDataType::COMPLEX128:
      status = SetTensorData(tensor_proto.double_data_size(), tensor_proto.double_data(),
                             tensor_proto.double_data_size(), tensor);
      break;
    // for uint64 and uint32 values
    case OnnxDataType::UINT64:
    case OnnxDataType::UINT32:
      status = SetTensorData(tensor_proto.uint64_data_size(), tensor_proto.uint64_data(), count, tensor);
      break;
    // for int4 values (packed: 8 int4 per int32, little-endian, lower index in lower nibble).
    // int32_data stores packed int4 values; direct byte copy since GE DT_INT4 is also packed.
    // Use GetSizeInBytes to get exact packed byte count (int32_data may have padding slots).
    case OnnxDataType::INT4: {
      int64_t byte_size = ge::GetSizeInBytes(static_cast<int64_t>(count), ge::DataType::DT_INT4);
      int64_t available = static_cast<int64_t>(tensor_proto.int32_data_size()) * static_cast<int64_t>(sizeof(int32_t));
      if (byte_size > 0 && available > 0) {
        int64_t copy_size = (byte_size < available) ? byte_size : available;
        tensor.SetData(PtrToPtr<const int32_t, const uint8_t>(tensor_proto.int32_data().data()),
                       static_cast<size_t>(copy_size));
      }
      break;
    }
    default:
      break;
  }
  return status;
}

Status OnnxConstantParser::ParseConvertTensor(const ge::onnx::TensorProto &tensor_proto, ge::Tensor &tensor) {
  // convert shape and format
  std::vector<int64_t> tmp_shape;
  int count = 1;
  for (int i = 0; i < tensor_proto.dims_size(); i++) {
    tmp_shape.push_back(tensor_proto.dims(i));
    int64_t dim = tmp_shape[i];
    // support weights shape [0],have no weights
    // count 为 int32，上界必须按 INT32_MAX 判断；按 INT64_MAX 判会让乘积窄化后静默截断
    if (dim < 0 || (count != 0 && (dim > static_cast<int64_t>(INT32_MAX) / count))) {
      REPORT_INNER_ERR_MSG("E19999",
                           "Dim[%d] value %" PRId64
                           " is invalid: dim must be >= 0 and dim * count(%d) must not "
                           "exceed INT32_MAX.",
                           i, dim, count);
      GELOGE(FAILED,
             "[Check][Param] Dim[%d] value %" PRId64
             " is invalid: dim must be >= 0 and dim * count(%d) must not "
             "exceed INT32_MAX.",
             i, dim, count);
      return FAILED;
    }
    count *= dim;
  };
  TensorDesc tensor_desc = tensor.GetTensorDesc();
  tensor_desc.SetShape(ge::Shape(tmp_shape));
  tensor.SetTensorDesc(tensor_desc);

  // set data
  if (ParseConvertData(tensor_proto, tensor, count) != SUCCESS) {
    GELOGE(FAILED, "[Invoke][ParseConvertData]Convert ge tensor data and format failed.");
    return FAILED;
  }
  return SUCCESS;
}

Status OnnxConstantParser::ParseConvertDataType(const ge::onnx::TensorProto &tensor_proto, ge::Tensor &tensor) {
  int64_t data_type = tensor_proto.data_type();
  ge::DataType type = ge::OnnxUtil::ConvertOnnxDataType(data_type);
  if (type == ge::DataType::DT_UNDEFINED) {
    REPORT_INNER_ERR_MSG("E19999", "tensor_proto data type %" PRId64 " is undefined.", data_type);
    GELOGE(domi::PARAM_INVALID, "[Check][Param] tensor_proto data type %" PRId64 " is undefined.", data_type);
    return FAILED;
  }

  TensorDesc tensor_desc = tensor.GetTensorDesc();
  tensor_desc.SetDataType(ge::DataType(type));
  tensor.SetTensorDesc(tensor_desc);
  return SUCCESS;
}

Status OnnxConstantParser::ParseConstFromInput(const ge::onnx::NodeProto *op_src, ge::Operator &op_def) {
  GE_CHECK_NOTNULL(op_src);
  const NodeProto *node = PtrToPtr<const ge::onnx::NodeProto, const NodeProto>(op_src);

  // Get const Tensor from node. ONNX Constant supports exactly one of:
  // value / value_float / value_floats / value_int / value_ints / value_string / value_strings.
  Tensor tensor;
  bool has_value = false;
  for (const auto &it : node->attribute()) {
    ge::onnx::TensorProto tensor_proto;
    if (it.name() == ge::kAttrNameValue) {
      tensor_proto = it.t();
    } else if (it.name() == kAttrNameSparseValue) {
      REPORT_INNER_ERR_MSG("E19999", "node %s: attribute %s is not supported.", node->name().c_str(),
                           kAttrNameSparseValue);
      GELOGE(domi::PARAM_INVALID, "[Check][Param] node %s: attribute %s is not supported.", node->name().c_str(),
             kAttrNameSparseValue);
      return FAILED;
    } else if (BuildTensorProtoFromValueAttr(it, tensor_proto) != SUCCESS) {
      continue;
    }

    if (ParseConvertDataType(tensor_proto, tensor) != SUCCESS) {
      GELOGE(FAILED, "[Check][Param] Convert ge tensor data type failed, attribute name is %s.", it.name().c_str());
      return FAILED;
    }

    if (ParseConvertTensor(tensor_proto, tensor) != SUCCESS) {
      GELOGE(FAILED, "[Check][Param] Convert ge tensor shape and format failed, attribute name is %s.",
             it.name().c_str());
      return FAILED;
    }
    has_value = true;
    break;
  }

  if (!has_value) {
    // Keep the historical behavior for malformed nodes that carry no value attribute at all
    // (some hand-written test models rely on it): set an empty tensor and continue.
    GELOGW("node %s has no value attribute, set an empty tensor.", node->name().c_str());
  }
  op_def.SetAttr(ge::kAttrNameValue, tensor);
  return SUCCESS;
}

Status OnnxConstantParser::ParseParams(const Message *op_src, ge::Operator &op_def) {
  GE_CHECK_NOTNULL(op_src);
  const ge::onnx::NodeProto *node = PtrToPtr<const Message, const ge::onnx::NodeProto>(op_src);
  GE_CHECK_NOTNULL(node);
  GELOGD("Onnx op node name = %s, op type= %s, parse params", node->name().c_str(), node->op_type().c_str());

  if (ParseConstFromInput(node, op_def) != SUCCESS) {
    GELOGE(FAILED, "[Parse][Constant] node %s failed", node->name().c_str());
    return FAILED;
  }
  return SUCCESS;
}

REGISTER_OP_PARSER_CREATOR(ONNX, kConstant, OnnxConstantParser);
}  // namespace ge
