/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_COMMON_OM2_DYNAMIC_CODEGEN_KERNEL_ENGINE_AICORE_RESOLVE_FUNC_HANDLE_KERNEL_CODE_BUILDER_H_
#define AIR_COMMON_OM2_DYNAMIC_CODEGEN_KERNEL_ENGINE_AICORE_RESOLVE_FUNC_HANDLE_KERNEL_CODE_BUILDER_H_

#include <cstddef>
#include <cstdint>
#include <memory>

#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"

namespace gert {
namespace om2 {
inline constexpr char kResolveHelper[] = "ResolveCachedFuncHandle";
inline constexpr size_t kCacheOperand = 5U;
std::shared_ptr<KernelCodeBuilder> CreateCacheableResolveFuncHandleCodeBuilder(uint32_t cache_chain, uint32_t bin_chain,
                                                                               uint32_t key_chain, uint32_t name_chain,
                                                                               uint32_t flag_chain, uint32_t out_chain,
                                                                               bool kernel_name_is_const);
}  // namespace om2
}  // namespace gert
#endif  // AIR_COMMON_OM2_DYNAMIC_CODEGEN_KERNEL_ENGINE_AICORE_RESOLVE_FUNC_HANDLE_KERNEL_CODE_BUILDER_H_
