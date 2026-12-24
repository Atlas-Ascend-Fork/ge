/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_AICPU_H_
#define OM2_KERNEL_AICPU_H_

namespace om2 {
namespace {
constexpr int32_t kCpuKernelModeJson = 0;
constexpr int32_t kCpuKernelModeData = 2;

static int32_t LoadAicpuBinFileImpl(Runtime &opaque, const char *json_path, gert::Chain &output, gert::Chain *lease) {
  auto &runtime = AsRuntime(opaque);
  output.Set(nullptr, nullptr);
  if (lease != nullptr) {
    lease->Set(nullptr, nullptr);
  }
  if (json_path[0] == '\0') {
    return kOk;
  }
  const std::string path(json_path);
  auto iter = runtime.aicpu_bin_handles_.find(path);
  if (iter == runtime.aicpu_bin_handles_.end()) {
    aclrtBinaryLoadOption option{};
    option.type = ACL_RT_BINARY_LOAD_OPT_CPU_KERNEL_MODE;
    option.value.cpuKernelMode = kCpuKernelModeJson;
    aclrtBinaryLoadOptions options{&option, 1U};
    aclrtBinHandle handle = nullptr;
    if ((aclrtBinaryLoadFromFile(json_path, &options, &handle) != ACL_SUCCESS) || (handle == nullptr)) {
      return kFailed;
    }
    iter = runtime.aicpu_bin_handles_.emplace(path, handle).first;
  }
  output.Set(iter->second, nullptr);
  return kOk;
}

}  // namespace

OM2_PRIVATE int32_t LoadAicpuBinFile(Runtime &runtime, gert::Chain &output, const char *json_path) {
  return LoadAicpuBinFileImpl(runtime, json_path, output, nullptr);
}

OM2_PRIVATE int32_t LoadAicpuBinFile(Runtime &runtime, gert::Chain &output, gert::Chain &lease, const char *json_path) {
  return LoadAicpuBinFileImpl(runtime, json_path, output, &lease);
}

aclError RuntimeImpl::CustAicpuBinResource::Release() {
  if (handle == nullptr) {
    return kOk;
  }
  aclrtContext current = nullptr;
  const auto context_ret = aclrtGetCurrentContext(&current);
  if ((context_ret != ACL_SUCCESS) && (context_ret != ACL_ERROR_RT_CONTEXT_NULL)) {
    return kFailed;
  }
  if (context_ret == ACL_ERROR_RT_CONTEXT_NULL) {
    current = nullptr;
  }
  const bool switch_context = current != owner_context;
  if (switch_context && (aclrtSetCurrentContext(owner_context) != ACL_SUCCESS)) {
    return kFailed;
  }
  const auto ret = aclrtBinaryUnLoad(handle);
  if (ret == ACL_SUCCESS) {
    handle = nullptr;
    owner_context = nullptr;
    output_chain->Set(nullptr, nullptr);
  }
  // Match the runtime lease: an initially unbound caller keeps the owner's context.
  if (switch_context && (current != nullptr) && (aclrtSetCurrentContext(current) != ACL_SUCCESS)) {
    return kFailed;
  }
  return ret == ACL_SUCCESS ? kOk : kFailed;
}

OM2_PRIVATE int32_t ReleaseCustAicpuBin(gert::Chain &lease_chain) {
  auto *resource = lease_chain.GetValue<RuntimeImpl::CustAicpuBinResource *>();
  if (resource == nullptr) {
    return kOk;
  }
  const auto ret = resource->Release();
  if (resource->handle == nullptr) {
    lease_chain.Set(nullptr, nullptr);
  }
  return ret;
}

OM2_PRIVATE int32_t LoadCustAicpuBin(Runtime &opaque, gert::Chain &output, gert::Chain &lease, const char *key) {
  auto &runtime = AsRuntime(opaque);
  const auto *binary = runtime.binaries_.Find(key);
  if (binary == nullptr) {
    return kFailed;
  }
  auto &resource = runtime.cust_aicpu_bin_resources_[&lease];
  OM2_ASSERT_SUCCESS(resource.Release());
  resource.output_chain = &output;
  output.Set(nullptr, nullptr);
  lease.Set(nullptr, nullptr);
  if ((aclrtGetCurrentContext(&resource.owner_context) != ACL_SUCCESS) || (resource.owner_context == nullptr)) {
    return kFailed;
  }
  aclrtBinaryLoadOption option{};
  option.type = ACL_RT_BINARY_LOAD_OPT_CPU_KERNEL_MODE;
  option.value.cpuKernelMode = kCpuKernelModeData;
  const aclrtBinaryLoadOptions options{&option, 1U};
  const auto ret = aclrtBinaryLoadFromData(&binary->placeholder, binary->length, &options, &resource.handle);
  if ((ret != ACL_SUCCESS) || (resource.handle == nullptr)) {
    return kFailed;
  }
  output.Set(resource.handle, nullptr);
  lease.Set(&resource, nullptr);
  return kOk;
}
}  // namespace om2

#endif  // OM2_KERNEL_AICPU_H_
