/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <array>
#include <cstdio>
#include <vector>
#include "acl/acl.h"

#define INFO_LOG(fmt, ...) printf("[INFO] " fmt "\n", ##__VA_ARGS__)
#define ERROR_LOG(fmt, ...) printf("[ERROR] " fmt "\n", ##__VA_ARGS__)

namespace {
constexpr int kExpectedArgc = 2;
constexpr size_t kElementCount = 8192;
constexpr size_t kBufferSize = kElementCount * sizeof(float);
constexpr size_t kExecutionCount = 2U;

bool ReleaseDataset(aclmdlDataset *dataset) {
  if (dataset == nullptr) {
    return true;
  }

  bool success = true;
  const size_t bufferCount = aclmdlGetDatasetNumBuffers(dataset);
  for (size_t i = 0U; i < bufferCount; ++i) {
    aclDataBuffer *dataBuffer = aclmdlGetDatasetBuffer(dataset, i);
    if (dataBuffer == nullptr) {
      ERROR_LOG("aclmdlGetDatasetBuffer failed, index: %zu", i);
      success = false;
      continue;
    }

    void *deviceAddr = aclGetDataBufferAddr(dataBuffer);
    if (deviceAddr != nullptr) {
      const aclError freeRet = aclrtFree(deviceAddr);
      if (freeRet != ACL_SUCCESS) {
        ERROR_LOG("aclrtFree failed, index: %zu, error code: %d", i, freeRet);
        success = false;
      }
    }
    const aclError destroyBufferRet = aclDestroyDataBuffer(dataBuffer);
    if (destroyBufferRet != ACL_SUCCESS) {
      ERROR_LOG("aclDestroyDataBuffer failed, index: %zu, error code: %d", i, destroyBufferRet);
      success = false;
    }
  }

  const aclError destroyDatasetRet = aclmdlDestroyDataset(dataset);
  if (destroyDatasetRet != ACL_SUCCESS) {
    ERROR_LOG("aclmdlDestroyDataset failed, error code: %d", destroyDatasetRet);
    success = false;
  }
  return success;
}
bool AddBuffer(aclmdlDataset *dataset, float value) {
  const std::vector<float> hostData(kElementCount, value);
  void *deviceAddr = nullptr;
  aclError ret = aclrtMalloc(&deviceAddr, kBufferSize, ACL_MEM_MALLOC_NORMAL_ONLY);
  if (ret != ACL_SUCCESS) {
    ERROR_LOG("aclrtMalloc failed, error code: %d", ret);
    return false;
  }
  aclDataBuffer *buffer = nullptr;
  ret = aclrtMemcpy(deviceAddr, kBufferSize, hostData.data(), kBufferSize, ACL_MEMCPY_HOST_TO_DEVICE);
  if (ret == ACL_SUCCESS) {
    buffer = aclCreateDataBuffer(deviceAddr, kBufferSize);
    if (buffer != nullptr) {
      ret = aclmdlAddDatasetBuffer(dataset, buffer);
      if (ret == ACL_SUCCESS) {
        return true;
      }
      ERROR_LOG("aclmdlAddDatasetBuffer failed, error code: %d", ret);
      (void)aclDestroyDataBuffer(buffer);
    } else {
      ERROR_LOG("aclCreateDataBuffer failed");
    }
  } else {
    ERROR_LOG("aclrtMemcpy to device failed, error code: %d", ret);
  }
  (void)aclrtFree(deviceAddr);
  return false;
}

struct Execution {
  float x1;
  float x2;
  aclmdlDataset *inputs = nullptr;
  aclmdlDataset *output = nullptr;
};

bool PrepareExecution(Execution &execution) {
  execution.inputs = aclmdlCreateDataset();
  execution.output = aclmdlCreateDataset();
  if (execution.inputs == nullptr || execution.output == nullptr) {
    ERROR_LOG("aclmdlCreateDataset failed");
    return false;
  }
  return AddBuffer(execution.inputs, execution.x1) && AddBuffer(execution.inputs, execution.x2) &&
         AddBuffer(execution.output, 0.0F);
}

bool ExecuteAndCheck(uint32_t modelId, const Execution &execution) {
  aclError ret = aclmdlExecute(modelId, execution.inputs, execution.output);
  if (ret != ACL_SUCCESS) {
    ERROR_LOG("aclmdlExecute failed, error code: %d", ret);
    return false;
  }

  const auto *buffer = aclmdlGetDatasetBuffer(execution.output, 0U);
  const void *deviceAddr = aclGetDataBufferAddr(buffer);
  std::vector<float> hostOut(kElementCount);
  ret = aclrtMemcpy(hostOut.data(), kBufferSize, deviceAddr, kBufferSize, ACL_MEMCPY_DEVICE_TO_HOST);
  if (ret != ACL_SUCCESS) {
    ERROR_LOG("aclrtMemcpy from device failed, error code: %d", ret);
    return false;
  }

  const float expected = execution.x1 + execution.x2;
  for (size_t i = 0U; i < hostOut.size(); ++i) {
    if (hostOut[i] != expected) {
      ERROR_LOG("Output mismatch at index %zu: expected %f, got %f", i, expected, hostOut[i]);
      return false;
    }
  }
  INFO_LOG("All %zu output elements match %f", hostOut.size(), expected);
  return true;
}
}  // namespace

int main(int argc, char *argv[]) {
  if (argc != kExpectedArgc) {
    ERROR_LOG("Usage: %s <model_path>", argv[0]);
    return 1;
  }

  const char *modelPath = argv[1];
  const int32_t deviceId = 0;
  int result = 1;
  bool acl_initialized = false;
  bool device_set = false;
  bool model_loaded = false;
  uint32_t modelId = 0U;
  aclmdlDesc *modelDesc = nullptr;
  // Keep both sets allocated so their device addresses stay distinct.
  std::array<Execution, kExecutionCount> executions{{{1.0F, 2.0F}, {4.0F, 8.0F}}};

  do {
    aclError ret = aclInit(nullptr);
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclInit failed, error code: %d", ret);
      break;
    }
    acl_initialized = true;

    ret = aclrtSetDevice(deviceId);
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclrtSetDevice failed, error code: %d", ret);
      break;
    }
    device_set = true;

    ret = aclmdlLoadFromFile(modelPath, &modelId);
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclmdlLoadFromFile failed, error code: %d", ret);
      break;
    }
    model_loaded = true;

    modelDesc = aclmdlCreateDesc();
    if (modelDesc == nullptr) {
      ERROR_LOG("aclmdlCreateDesc failed");
      break;
    }
    ret = aclmdlGetDesc(modelDesc, modelId);
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclmdlGetDesc failed, error code: %d", ret);
      break;
    }

    if (aclmdlGetNumInputs(modelDesc) != 2U || aclmdlGetNumOutputs(modelDesc) != 1U ||
        aclmdlGetInputSizeByIndex(modelDesc, 0U) != kBufferSize ||
        aclmdlGetInputSizeByIndex(modelDesc, 1U) != kBufferSize ||
        aclmdlGetOutputSizeByIndex(modelDesc, 0U) != kBufferSize ||
        aclmdlGetInputDataType(modelDesc, 0U) != ACL_FLOAT || aclmdlGetInputDataType(modelDesc, 1U) != ACL_FLOAT ||
        aclmdlGetOutputDataType(modelDesc, 0U) != ACL_FLOAT) {
      ERROR_LOG("Expected two inputs and one output with %zu float32 elements each", kElementCount);
      break;
    }

    if (!PrepareExecution(executions[0]) || !PrepareExecution(executions[1])) {
      break;
    }
    if (!ExecuteAndCheck(modelId, executions[0]) || !ExecuteAndCheck(modelId, executions[1])) {
      break;
    }
    INFO_LOG("Address refresh check passed with two sets of device buffers");
    result = 0;
  } while (false);

  for (const auto &execution : executions) {
    if (!ReleaseDataset(execution.output)) {
      result = 1;
    }
    if (!ReleaseDataset(execution.inputs)) {
      result = 1;
    }
  }
  if (modelDesc != nullptr) {
    const aclError ret = aclmdlDestroyDesc(modelDesc);
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclmdlDestroyDesc failed, error code: %d", ret);
      result = 1;
    }
  }
  if (model_loaded) {
    const aclError ret = aclmdlUnload(modelId);
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclmdlUnload failed, error code: %d", ret);
      result = 1;
    }
  }
  if (device_set) {
    const aclError ret = aclrtResetDevice(deviceId);
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclrtResetDevice failed, error code: %d", ret);
      result = 1;
    }
  }
  if (acl_initialized) {
    const aclError ret = aclFinalize();
    if (ret != ACL_SUCCESS) {
      ERROR_LOG("aclFinalize failed, error code: %d", ret);
      result = 1;
    }
  }

  return result;
}
