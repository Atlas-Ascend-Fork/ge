/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_PROGRAM_SOURCE_EMITTER_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_PROGRAM_SOURCE_EMITTER_H_

#include "common/om2/dynamic_codegen/program_codegen_model.h"
#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"
#include "common/om2/dynamic_codegen/runtime_source_emitter.h"

namespace gert {
namespace om2 {
namespace codegen_detail {
#if defined(__GNUC__)
#pragma GCC visibility push(hidden)
#endif
bool MergeExecConstants(const ProgramVariants &programs, DynamicProgramModel &serial, DynamicProgramModel *mt,
                        std::vector<uint8_t> &blob);
bool BuildExecutableSource(const ProgramVariants *programs, DynamicProgramModel &serial, DynamicProgramModel *mt,
                           const MultiThreadScheduleDescStorage *input, const ProgramBodyCodegenOption &option,
                           GeneratedProgramSources &sources);
#if defined(__GNUC__)
#pragma GCC visibility pop
#endif
}  // namespace codegen_detail
}  // namespace om2
}  // namespace gert

#endif
