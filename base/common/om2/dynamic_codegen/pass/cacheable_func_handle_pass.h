/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_COMMON_OM2_DYNAMIC_CODEGEN_PASS_CACHEABLE_FUNC_HANDLE_PASS_H_
#define AIR_COMMON_OM2_DYNAMIC_CODEGEN_PASS_CACHEABLE_FUNC_HANDLE_PASS_H_

#include "ge_common/ge_common_api_types.h"
#include "program_pass.h"

namespace gert {
namespace om2 {
class CacheableFuncHandlePass final : public ProgramPass {
 public:
  const char *Name() const override {
    return "CacheableFuncHandle";
  }
  ge::Status Run(ProgramInfo &program_info, const ProgramOptimizeOption &option, bool &changed) override;
};
}  // namespace om2
}  // namespace gert
#endif  // AIR_COMMON_OM2_DYNAMIC_CODEGEN_PASS_CACHEABLE_FUNC_HANDLE_PASS_H_
