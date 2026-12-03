/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <cmath>
#include <cstdint>
#include <iostream>
#include <memory>
#include <vector>

#include "acl/acl.h"

namespace {
constexpr int32_t kDeviceId = 0;
constexpr int kExpectedArgc = 2;
constexpr int64_t kElements = 8192;
constexpr size_t kTensorBytes = kElements * sizeof(float);
constexpr float kTolerance = 1e-6F;

bool CheckAcl(aclError status, const char *action) {
  if (status == ACL_SUCCESS) {
    return true;
  }
  std::cerr << action << " failed, error code: " << status << std::endl;
  const char *detail = aclGetRecentErrMsg();
  if (detail != nullptr && detail[0] != '\0') {
    std::cerr << detail << std::endl;
  }
  return false;
}

bool CheckTensor(aclmdlDesc *desc, size_t index, bool input) {
  aclmdlIODims dims{};
  if (!CheckAcl(input ? aclmdlGetInputDims(desc, index, &dims) : aclmdlGetOutputDims(desc, index, &dims),
                input ? "aclmdlGetInputDims" : "aclmdlGetOutputDims")) {
    return false;
  }
  const auto dtype = input ? aclmdlGetInputDataType(desc, index) : aclmdlGetOutputDataType(desc, index);
  const auto format = input ? aclmdlGetInputFormat(desc, index) : aclmdlGetOutputFormat(desc, index);
  const auto bytes = input ? aclmdlGetInputSizeByIndex(desc, index) : aclmdlGetOutputSizeByIndex(desc, index);
  if (dims.dimCount != 1U || dims.dims[0] != kElements || dtype != ACL_FLOAT || format != ACL_FORMAT_ND ||
      bytes != kTensorBytes) {
    std::cerr << (input ? "Input" : "Output") << '[' << index << "]: expected FP32 ND [8192], " << kTensorBytes
              << " bytes; got rank " << dims.dimCount << ", first dimension " << dims.dims[0] << ", dtype " << dtype
              << ", format " << format << ", bytes " << bytes << std::endl;
    return false;
  }
  std::cout << (input ? "Input" : "Output") << '[' << index << "]: FP32 ND [8192], " << bytes << " bytes" << std::endl;
  return true;
}

// The dataset references these buffers but does not own them or the device memory.
struct DeviceBuffer {
  std::unique_ptr<void, decltype(&aclrtFree)> memory{nullptr, aclrtFree};
  std::unique_ptr<aclDataBuffer, decltype(&aclDestroyDataBuffer)> buffer{nullptr, aclDestroyDataBuffer};

  bool AddTo(aclmdlDataset *dataset) {
    void *ptr = nullptr;
    if (!CheckAcl(aclrtMalloc(&ptr, kTensorBytes, ACL_MEM_MALLOC_NORMAL_ONLY), "aclrtMalloc")) {
      return false;
    }
    memory.reset(ptr);
    buffer.reset(aclCreateDataBuffer(ptr, kTensorBytes));
    if (buffer == nullptr) {
      std::cerr << "aclCreateDataBuffer failed" << std::endl;
      return false;
    }
    return CheckAcl(aclmdlAddDatasetBuffer(dataset, buffer.get()), "aclmdlAddDatasetBuffer");
  }
};

bool RunCase(uint32_t modelId, aclmdlDataset *inputs, aclmdlDataset *outputs, void *xDev, void *yDev, void *zDev,
             float sign, const char *label) {
  std::vector<float> x(kElements), y(kElements), z(kElements);
  for (size_t i = 0U; i < x.size(); ++i) {
    x[i] = sign * static_cast<float>(i % 17U);
    y[i] = static_cast<float>(i % 7U);
  }
  // Poison the output with NaNs so unwritten elements cannot pass, even when the expected value is zero.
  if (!CheckAcl(aclrtMemcpy(xDev, kTensorBytes, x.data(), kTensorBytes, ACL_MEMCPY_HOST_TO_DEVICE),
                "copy x to device") ||
      !CheckAcl(aclrtMemcpy(yDev, kTensorBytes, y.data(), kTensorBytes, ACL_MEMCPY_HOST_TO_DEVICE),
                "copy y to device") ||
      !CheckAcl(aclrtMemset(zDev, kTensorBytes, 0xFF, kTensorBytes), "initialize device output") ||
      !CheckAcl(aclmdlExecute(modelId, inputs, outputs), "aclmdlExecute") ||
      !CheckAcl(aclrtMemcpy(z.data(), kTensorBytes, zDev, kTensorBytes, ACL_MEMCPY_DEVICE_TO_HOST),
                "copy output to host")) {
    return false;
  }
  for (size_t i = 0U; i < z.size(); ++i) {
    const float expected = x[i] + y[i];
    if (!std::isfinite(z[i]) || std::abs(z[i] - expected) > kTolerance * (1.0F + std::abs(expected))) {
      std::cerr << label << ": output[" << i << "] expected " << expected << ", got " << z[i] << std::endl;
      return false;
    }
  }
  std::cout << label << ": checked all " << kElements << " output elements against host reference" << std::endl;
  return true;
}

bool VerifyModel(uint32_t modelId) {
  const std::unique_ptr<aclmdlDesc, decltype(&aclmdlDestroyDesc)> desc(aclmdlCreateDesc(), aclmdlDestroyDesc);
  if (desc == nullptr) {
    std::cerr << "aclmdlCreateDesc failed" << std::endl;
    return false;
  }
  if (!CheckAcl(aclmdlGetDesc(desc.get(), modelId), "aclmdlGetDesc")) {
    return false;
  }
  const size_t numInputs = aclmdlGetNumInputs(desc.get());
  const size_t numOutputs = aclmdlGetNumOutputs(desc.get());
  if (numInputs != 2U || numOutputs != 1U) {
    std::cerr << "Expected 2 inputs and 1 output, got " << numInputs << " inputs and " << numOutputs << " outputs"
              << std::endl;
    return false;
  }
  if (!CheckTensor(desc.get(), 0, true) || !CheckTensor(desc.get(), 1, true) || !CheckTensor(desc.get(), 0, false)) {
    return false;
  }

  DeviceBuffer x, y, z;
  const std::unique_ptr<aclmdlDataset, decltype(&aclmdlDestroyDataset)> inputs(aclmdlCreateDataset(),
                                                                               aclmdlDestroyDataset);
  const std::unique_ptr<aclmdlDataset, decltype(&aclmdlDestroyDataset)> outputs(aclmdlCreateDataset(),
                                                                                aclmdlDestroyDataset);
  if (inputs == nullptr || outputs == nullptr) {
    std::cerr << "aclmdlCreateDataset failed" << std::endl;
    return false;
  }
  if (!x.AddTo(inputs.get()) || !y.AddTo(inputs.get()) || !z.AddTo(outputs.get())) {
    return false;
  }
  return RunCase(modelId, inputs.get(), outputs.get(), x.memory.get(), y.memory.get(), z.memory.get(), 1.0F,
                 "first run") &&
         RunCase(modelId, inputs.get(), outputs.get(), x.memory.get(), y.memory.get(), z.memory.get(), -1.0F,
                 "second run");
}

bool LoadAndVerify(const char *path) {
  uint32_t modelId = 0U;
  if (!CheckAcl(aclmdlLoadFromFile(path, &modelId), "aclmdlLoadFromFile")) {
    return false;
  }
  const bool passed = VerifyModel(modelId);
  return CheckAcl(aclmdlUnload(modelId), "aclmdlUnload") && passed;
}
}  // namespace

int main(int argc, char *argv[]) {
  if (argc != kExpectedArgc) {
    std::cerr << "Usage: " << argv[0] << " <model_path>" << std::endl;
    return 1;
  }
  if (!CheckAcl(aclInit(nullptr), "aclInit")) {
    return 1;
  }
  bool passed = false;
  if (CheckAcl(aclrtSetDevice(kDeviceId), "aclrtSetDevice")) {
    passed = LoadAndVerify(argv[1]);
    passed = CheckAcl(aclrtResetDevice(kDeviceId), "aclrtResetDevice") && passed;
  }
  if (!CheckAcl(aclFinalize(), "aclFinalize") || !passed) {
    return 1;
  }
  std::cout << "PASS: 2 cases (first run, second run)" << std::endl;
  return 0;
}
