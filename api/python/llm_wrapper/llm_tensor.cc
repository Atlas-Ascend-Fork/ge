/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "llm_tensor.h"
#include "common/llm_datadist_mem_utils.h"
#include "common/llm_checker.h"
#include "common/def_types.h"
#include "common/llm_utils.h"
#include <cstring>

namespace py = pybind11;

namespace llm {
std::map<uintptr_t, std::shared_ptr<ge::Tensor>> LLMTensor::ge_tensors;
std::mutex LLMTensor::mu_tensors;

namespace {
ge::Status SplitToStrVector(const char *data_ptr, const size_t data_size, const size_t ele_num,
                            std::vector<ge::AscendString> &res) {
  LLM_CHK_BOOL_RET_STATUS(data_ptr != nullptr, ge::LLM_PARAM_INVALID, "string data_ptr is null");
  LLM_CHK_BOOL_RET_STATUS(ele_num > 0U, ge::LLM_PARAM_INVALID, "string ele_num must be > 0");
  LLM_CHK_BOOL_RET_STATUS(data_size >= ele_num, ge::LLM_PARAM_INVALID, "string data_size is too small");
  const size_t byte_num_per_ele = data_size / ele_num;
  res.reserve(ele_num);
  for (size_t i = 0UL; i < ele_num; ++i) {
    const char *elem_ptr = data_ptr + i * byte_num_per_ele;
    const size_t actual_len = strnlen(elem_ptr, byte_num_per_ele);
    (void)res.emplace_back(elem_ptr, actual_len);
  }
  return ge::SUCCESS;
}

bool CheckMulOverflow(int64_t a, int64_t b) {
  return llm::LLMUtils::CheckMultiplyOverflowInt64(a, b);
}

// Python struct-module format string of a GE data type, nullptr when there is no native view.
const char *PyFormatChar(ge::DataType data_type) {
  switch (data_type) {
    case ge::DT_BOOL:
      return py::format_descriptor<bool>::value;
    case ge::DT_INT8:
      return py::format_descriptor<int8_t>::value;
    case ge::DT_UINT8:
      return py::format_descriptor<uint8_t>::value;
    case ge::DT_FLOAT16:
    case ge::DT_BF16:
    case ge::DT_INT16:
      return py::format_descriptor<int16_t>::value;
    case ge::DT_UINT16:
      return py::format_descriptor<uint16_t>::value;
    case ge::DT_INT32:
      return py::format_descriptor<int32_t>::value;
    case ge::DT_UINT32:
      return py::format_descriptor<uint32_t>::value;
    case ge::DT_INT64:
      return py::format_descriptor<int64_t>::value;
    case ge::DT_UINT64:
      return py::format_descriptor<uint64_t>::value;
    case ge::DT_FLOAT:
      return py::format_descriptor<float>::value;
    case ge::DT_DOUBLE:
      return py::format_descriptor<double>::value;
    default:
      return nullptr;
  }
}

py::memoryview EmptyReadonlyView() {
  return py::memoryview::from_memory(nullptr, 0, true);
}

ge::Status ValidateHostMemoryView(const ge::Tensor &tensor, const ge::TensorDesc &tensor_desc, ssize_t item_size) {
  LLM_CHK_BOOL_RET_STATUS(tensor_desc.GetPlacement() != ge::Placement::kPlacementDevice, ge::LLM_PARAM_INVALID,
                          "device tensor cannot be exposed as host memoryview");
  LLM_CHK_BOOL_RET_STATUS(item_size > 0, ge::LLM_PARAM_INVALID, "invalid item_size");
  const auto dims = tensor_desc.GetShape().GetDims();
  int64_t element_cnt = 1;
  for (const auto dim : dims) {
    LLM_CHK_BOOL_RET_STATUS(dim >= 0, ge::LLM_PARAM_INVALID, "negative dim in shape");
    LLM_CHK_BOOL_RET_STATUS(!llm::LLMUtils::CheckMultiplyOverflowInt64(element_cnt, dim), ge::LLM_PARAM_INVALID,
                            "shape multiply overflow");
    element_cnt *= dim;
  }
  LLM_CHK_BOOL_RET_STATUS(!llm::LLMUtils::CheckMultiplyOverflowInt64(element_cnt, static_cast<int64_t>(item_size)),
                          ge::LLM_PARAM_INVALID, "tensor byte size overflow");
  const auto required_bytes = static_cast<size_t>(element_cnt * item_size);
  if (required_bytes > 0U) {
    LLM_CHK_BOOL_RET_STATUS(tensor.GetData() != nullptr, ge::LLM_PARAM_INVALID, "tensor data is null");
  }
  LLM_CHK_BOOL_RET_STATUS(required_bytes <= tensor.GetSize(), ge::LLM_PARAM_INVALID,
                          "requested view size exceeds tensor buffer");
  return ge::SUCCESS;
}
}  // namespace

ge::Status LLMTensor::Init(uintptr_t data_ptr, size_t data_size, ge::DataType data_type, std::vector<int64_t> &dims,
                           ge::Tensor &tensor) {
  if (data_size > 0U && data_ptr == 0U) {
    return ge::LLM_PARAM_INVALID;
  }
  ge::TensorDesc desc(ge::Shape(dims), ge::FORMAT_ND, data_type);
  (void)tensor.SetTensorDesc(desc);
  if (data_type == ge::DataType::DT_STRING) {
    const int64_t shape_size = desc.GetShape().GetShapeSize();
    LLM_CHK_BOOL_RET_STATUS(shape_size > 0, ge::LLM_PARAM_INVALID, "string tensor shape must be > 0");
    const size_t ele_num = static_cast<size_t>(shape_size);
    std::vector<ge::AscendString> string_vec;
    LLM_CHK_STATUS_RET(SplitToStrVector(reinterpret_cast<const char *>(data_ptr), data_size, ele_num, string_vec));
    (void)tensor.SetData(string_vec);
  } else if (data_size > 0U) {
    (void)tensor.SetData(reinterpret_cast<const uint8_t *>(data_ptr), data_size);
  }
  return ge::SUCCESS;
}

void LLMTensor::ComputeStrides(ssize_t item_size, const std::vector<int64_t> &dims, std::vector<ssize_t> &strides) {
  if (!dims.empty()) {
    (void)strides.emplace_back(item_size);
    auto stride = static_cast<int64_t>(item_size);
    for (auto it = dims.crbegin(); it != (dims.crend() - 1); it++) {
      if (CheckMulOverflow(stride, *it)) {
        throw std::overflow_error("Compute stride overflow.");
      }
      stride *= *it;
      (void)strides.emplace_back(static_cast<ssize_t>(stride));
    }
    std::reverse(strides.begin(), strides.end());
  }
}

int64_t LLMTensor::CalcTensorSize(const std::vector<int64_t> &shape, int32_t data_type) {
  int64_t tensor_size = -1;
  (void)llm::LLMUtils::CalcTensorMemSize(shape, static_cast<ge::DataType>(data_type), tensor_size);
  return tensor_size;
}

std::vector<uintptr_t> LLMTensor::BuildNpuTensors(const std::vector<int64_t> &shape, int32_t data_type,
                                                  size_t tensor_size, const std::vector<uintptr_t> &addresses) {
  ge::TensorDesc tensor_desc(ge::Shape(shape), ge::FORMAT_ND, static_cast<ge::DataType>(data_type));
  tensor_desc.SetPlacement(ge::Placement::kPlacementDevice);
  std::vector<uintptr_t> tensor_ids;
  tensor_ids.reserve(addresses.size());
  for (const auto address : addresses) {
    ge::Tensor tensor(tensor_desc);
    const auto npu_addr = llm::PtrToPtr<void, uint8_t>(llm::ValueToPtr(address));
    tensor.SetData(npu_addr, static_cast<size_t>(tensor_size), [](uint8_t *) {});
    auto tensor_id = AddTensor(tensor);
    tensor_ids.emplace_back(tensor_id);
  }
  return tensor_ids;
}

py::memoryview LLMTensor::ToReadonlyMemoryView(ge::Tensor &tensor) {
  const auto tensor_desc = tensor.GetTensorDesc();
  const auto data_type = tensor_desc.GetDataType();
  LLMLOGD("Transfer tensor data type:%d to numpy.", static_cast<int32_t>(data_type));
  const auto item_size = static_cast<ssize_t>(ge::GetSizeByDataType(data_type));
  if ((ValidateHostMemoryView(tensor, tensor_desc, item_size) != ge::SUCCESS) || (tensor.GetData() == nullptr)) {
    return EmptyReadonlyView();
  }
  const auto dims = tensor_desc.GetShape().GetDims();
  std::vector<ssize_t> strides;
  LLMTensor::ComputeStrides(item_size, dims, strides);
  const auto *format = PyFormatChar(data_type);
  if (format == nullptr) {
    return py::memoryview::from_memory(tensor.GetData(), tensor.GetSize(), true);
  }
  return py::memoryview::from_buffer(tensor.GetData(), item_size, format, dims, strides, true);
}

uintptr_t LLMTensor::BuildTensor(uintptr_t data_ptr, size_t data_size, int32_t data_type, std::vector<int64_t> &dims) {
  ge::Tensor tensor;
  // ASan UT aborts if this DSO throws. The build_tensor binding turns 0 into ValueError.
  if (LLMTensor::Init(data_ptr, data_size, static_cast<ge::DataType>(data_type), dims, tensor) != ge::SUCCESS) {
    return 0U;
  }
  return AddTensor(tensor);
}

std::pair<ge::Status, py::memoryview> LLMTensor::GetBuffer(uintptr_t tensor_id) {
  const auto tensor = GetTensor(tensor_id);
  std::pair<ge::Status, py::memoryview> result{ge::FAILED, py::memoryview::from_memory(nullptr, 0, true)};
  LLM_LOGE_IF(tensor == nullptr, "Failed to find tensor, id = %lu", tensor_id);
  if (tensor != nullptr) {
    const auto tensor_desc = tensor->GetTensorDesc();
    const auto item_size = static_cast<ssize_t>(ge::GetSizeByDataType(tensor_desc.GetDataType()));
    const auto validate_ret = ValidateHostMemoryView(*tensor, tensor_desc, item_size);
    if (validate_ret != ge::SUCCESS) {
      result.first = validate_ret;
      return result;
    }
    result.second = LLMTensor::ToReadonlyMemoryView(*tensor);
    result.first = ge::SUCCESS;
  }
  return result;
}

std::vector<std::string> LLMTensor::GetStringTensor(uintptr_t tensor_id) {
  const auto tensor = GetTensor(tensor_id);
  LLM_ASSERT_NOTNULL(tensor, "Failed to find tensor, id = %lu", tensor_id);
  const auto tensor_desc = tensor->GetTensorDesc();
  LLM_ASSERT_TRUE(tensor_desc.GetDataType() == ge::DT_STRING, "tensor is not string type, id = %lu", tensor_id);
  const int64_t shape_size = tensor_desc.GetShape().GetShapeSize();
  LLM_ASSERT_TRUE(shape_size > 0, "string tensor shape must be > 0");
  const size_t ele_num = static_cast<size_t>(shape_size);
  const auto tensor_size = tensor->GetSize();
  constexpr size_t kStringHeadSize = sizeof(ge::StringHead);
  LLM_ASSERT_TRUE(tensor->GetData() != nullptr, "string tensor data is null");
  LLM_ASSERT_TRUE(ele_num <= tensor_size / kStringHeadSize, "string element num out of range");
  std::vector<std::string> tensor_strs;
  const auto *data = tensor->GetData();
  for (size_t i = 0UL; i < ele_num; ++i) {
    const auto *head = reinterpret_cast<const ge::StringHead *>(data) + i;
    LLM_ASSERT_TRUE((head->addr >= 0) && (static_cast<uint64_t>(head->addr) <= static_cast<uint64_t>(tensor_size)),
                    "string head addr out of range");
    const size_t max_read = static_cast<size_t>(static_cast<uint64_t>(tensor_size) - static_cast<uint64_t>(head->addr));
    LLM_ASSERT_TRUE((head->len >= 0) && (static_cast<uint64_t>(head->len) <= static_cast<uint64_t>(max_read)),
                    "string head len out of range");
    if (head->len == 0) {
      (void)tensor_strs.emplace_back("");
      continue;
    }
    const size_t actual_len = strnlen(reinterpret_cast<const char *>(data + head->addr), max_read);
    const size_t safe_len = std::min(actual_len, static_cast<size_t>(head->len));
    (void)tensor_strs.emplace_back(reinterpret_cast<const char *>(data + head->addr), safe_len);
  }
  return tensor_strs;
}

uintptr_t LLMTensor::CloneTensor(uintptr_t tensor_id) {
  std::shared_ptr<ge::Tensor> new_tensor;
  const auto tensor = GetTensor(tensor_id);
  LLM_LOGE_IF(tensor == nullptr, "Failed to find tensor, id = %lu", tensor_id);
  if (tensor != nullptr) {
    new_tensor = llm::MakeShared<ge::Tensor>(tensor->Clone());
  }
  const auto key = reinterpret_cast<uintptr_t>(new_tensor.get());
  if (new_tensor != nullptr) {
    std::lock_guard<std::mutex> lk(mu_tensors);
    ge_tensors[key] = std::move(new_tensor);
  }
  return key;
}

std::shared_ptr<ge::Tensor> LLMTensor::GetTensor(uintptr_t tensor_id) {
  std::lock_guard<std::mutex> lk(mu_tensors);
  const auto it = ge_tensors.find(tensor_id);
  return it != ge_tensors.cend() ? it->second : nullptr;
}

void LLMTensor::DestroyTensor(uintptr_t tensor_id) {
  std::lock_guard<std::mutex> lk(mu_tensors);
  ge_tensors.erase(tensor_id);
  LLMLOGD("DestroyTensor %lu", tensor_id);
}

uintptr_t LLMTensor::AddTensor(const ge::Tensor &tensor) {
  auto shared_tensor = llm::MakeShared<ge::Tensor>(tensor);
  LLM_LOGE_IF(shared_tensor == nullptr, "Failed to create tensor");
  const auto tensor_id = reinterpret_cast<uintptr_t>(shared_tensor.get());
  if (shared_tensor != nullptr) {
    std::lock_guard<std::mutex> lk(mu_tensors);
    ge_tensors[tensor_id] = std::move(shared_tensor);
    LLMLOGD("AddTensor %lu", tensor_id);
  }
  return tensor_id;
}

ge::Status LLMTensor::TensorIdsToTensors(const std::vector<uintptr_t> &tensor_ids, std::vector<ge::Tensor> &tensors) {
  tensors.reserve(tensor_ids.size());
  for (const auto tensor_id : tensor_ids) {
    auto tensor = LLMTensor::GetTensor(tensor_id);
    LLM_CHECK_NOTNULL(tensor, "Failed to get tensor by id: %lu", tensor_id);
    tensors.emplace_back(*tensor);
  }
  return ge::SUCCESS;
}

std::vector<TensorIdAndDesc> LLMTensor::TensorsToTensorIdAndDescs(const std::vector<ge::Tensor> &tensors) {
  std::vector<TensorIdAndDesc> results;
  for (auto &tensor : tensors) {
    auto tensor_id = LLMTensor::AddTensor(tensor);
    auto tensor_tuple = std::make_tuple(tensor_id, static_cast<int32_t>(tensor.GetDataType()),
                                        tensor.GetTensorDesc().GetShape().GetDims());
    results.emplace_back(std::move(tensor_tuple));
  }
  return results;
}
}  // namespace llm
