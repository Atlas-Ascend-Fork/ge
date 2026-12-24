/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_KERNEL_RESOLVE_FUNC_HANDLE_H_
#define OM2_KERNEL_RESOLVE_FUNC_HANDLE_H_

#include "acl/acl_rt.h"
#include "exe_graph/runtime/kernel_context.h"

namespace om2 {
struct OM2_PRIVATE ResolveCache {
  const void *bin_handle;
  uint64_t tiling_key;
  const char *kernel_name;
  uint32_t with_handle_flag;
  void *func_handle;

  bool Matches(const void *bin, uint64_t key, const char *name, bool by_entry) const {
    if (func_handle == nullptr || bin_handle != bin) {
      return false;
    }
    return by_entry ? with_handle_flag != 0U && tiling_key == key : with_handle_flag == 0U && kernel_name == name;
  }
};

namespace {
static inline aclError ResolveCachedFuncHandle(const gert::Chain &bin_chain, const gert::Chain &key_chain,
                                               const gert::Chain &name_chain, const gert::Chain &flag_chain,
                                               gert::Chain &out_chain, gert::Chain &cache_chain,
                                               const bool kernel_name_is_const) {
  auto *cache = cache_chain.GetPointer<ResolveCache>();
  if (cache == nullptr) {
    return ACL_ERROR_FAILURE;
  }
  auto &slot = *cache;
  auto *bin_handle = bin_chain.GetValue<void *>();
  const auto *tiling_key_ptr = key_chain.GetPointer<uint64_t>();
  const auto *kernel_name = name_chain.GetValue<const char *>();
  auto *out = out_chain.GetPointer<void *>();
  if ((bin_handle == nullptr) || (tiling_key_ptr == nullptr) || (kernel_name == nullptr) || (out == nullptr)) {
    return ACL_ERROR_FAILURE;
  }
  const auto tiling_key = *tiling_key_ptr;
  const auto with_handle_flag = flag_chain.GetValue<uint32_t>();
  const bool by_entry = with_handle_flag != 0U;
  const bool cacheable = by_entry || kernel_name_is_const;
  if (cacheable && slot.Matches(bin_handle, tiling_key, kernel_name, by_entry)) {
    *out = slot.func_handle;
    return ACL_SUCCESS;
  }
  void *func_handle = nullptr;
  const auto ret = by_entry ? aclrtBinaryGetFunctionByEntry(bin_handle, tiling_key, &func_handle)
                            : aclrtBinaryGetFunction(bin_handle, kernel_name, &func_handle);
  if (ret != ACL_SUCCESS || func_handle == nullptr) {
    return ACL_ERROR_FAILURE;
  }
  if (cacheable) {
    slot = {bin_handle, tiling_key, kernel_name, with_handle_flag, func_handle};
  }
  *out = func_handle;
  return ACL_SUCCESS;
}
}  // namespace
}  // namespace om2
#endif  // OM2_KERNEL_RESOLVE_FUNC_HANDLE_H_
