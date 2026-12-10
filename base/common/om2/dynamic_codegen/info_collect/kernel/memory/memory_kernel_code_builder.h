/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_COMMON_OM2_DYNAMIC_CODEGEN_KERNEL_MEMORY_MEMORY_KERNEL_CODE_BUILDER_H_
#define AIR_COMMON_OM2_DYNAMIC_CODEGEN_KERNEL_MEMORY_MEMORY_KERNEL_CODE_BUILDER_H_

#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"

namespace gert {
namespace om2 {
std::shared_ptr<KernelCodeBuilder> CreateEmptyBatchHbmOutputCodeBuilder(uint32_t addrs);
std::shared_ptr<KernelCodeBuilder> CreateAllocBatchHbmCodeBuilder(uint32_t alloc, uint32_t sizes, uint32_t addrs);
std::shared_ptr<KernelCodeBuilder> CreateFreeBatchHbmCodeBuilder(uint32_t addrs);
std::shared_ptr<KernelCodeBuilder> CreateFreeMemoryCodeBuilder(uint32_t data);
std::shared_ptr<KernelCodeBuilder> CreateFreeTensorMemoryCodeBuilder(uint32_t tensor);
}  // namespace om2
}  // namespace gert
#endif  // AIR_COMMON_OM2_DYNAMIC_CODEGEN_KERNEL_MEMORY_MEMORY_KERNEL_CODE_BUILDER_H_
