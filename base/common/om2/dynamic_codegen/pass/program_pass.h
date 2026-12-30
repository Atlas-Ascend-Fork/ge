/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef AIR_COMMON_OM2_DYNAMIC_CODEGEN_PASS_PROGRAM_PASS_H_
#define AIR_COMMON_OM2_DYNAMIC_CODEGEN_PASS_PROGRAM_PASS_H_

#include <cstddef>

#include "common/om2/dynamic_codegen/info_collect/program_info.h"
#include "ge_common/ge_common_api_types.h"
#include "framework/common/ge_types.h"

namespace gert {
namespace om2 {
enum class ProgramOptimizeMode : size_t { kSerial = 1U, kMultithread = 2U };

struct ProgramOptimizeOption {
  ProgramOptimizeMode mode = ProgramOptimizeMode::kSerial;
  bool IsMultithread() const {
    return mode == ProgramOptimizeMode::kMultithread;
  }
};

class ProgramPass {
 public:
  virtual ~ProgramPass() = default;
  virtual const char *Name() const = 0;
  virtual ge::Status Run(ProgramInfo &program_info, const ProgramOptimizeOption &option, bool &changed) = 0;
};
}  // namespace om2
}  // namespace gert
#endif  // AIR_COMMON_OM2_DYNAMIC_CODEGEN_PASS_PROGRAM_PASS_H_
