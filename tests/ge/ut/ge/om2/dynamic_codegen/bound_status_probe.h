/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_OM2_TEST_BOUND_STATUS_PROBE_H_
#define GE_OM2_TEST_BOUND_STATUS_PROBE_H_

#include <cinttypes>
#include "exe_graph/runtime/kernel_context.h"

namespace om2 {
namespace {
inline int32_t ReadBoundStatus(gert::Chain &chain) {
  return static_cast<int32_t>(strtoimax(chain.GetValue<char *>(), nullptr, 10));
}
}  // namespace
}  // namespace om2
#endif
