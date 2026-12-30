/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_DYN_DIAGNOSTICS_H_
#define OM2_DYN_DIAGNOSTICS_H_

#include "runtime/om2_dyn_runtime_api.h"

namespace om2 {
// The caller guards these Load-only diagnostics with the sampled INFO level.
OM2_PRIVATE void DescribeSerialLoad(const Runtime &runtime, const LoadSelection &choice);
OM2_PRIVATE void DescribeMultithreadLoad(const Runtime &runtime, const Om2ModelDef &model, const LoadSelection &choice,
                                         const multithread::MultiThreadSchedule &schedule);
OM2_PRIVATE int32_t StartSerialExec(Exec &);
OM2_PRIVATE void StopSerialExec(Exec &);

// Only Trace=true execution entry points call these formatters.
OM2_PRIVATE void TraceModelKernel(const Runtime &runtime, const Om2ModelDef &model, uint64_t round, uint32_t phase,
                                  uint32_t index, bool begin);
OM2_PRIVATE void TraceModelBranch(const Runtime &runtime, uint64_t round, uint32_t region, uint32_t step,
                                  uint32_t selector, uint32_t value, uint32_t branch);
}  // namespace om2
#endif  // OM2_DYN_DIAGNOSTICS_H_
