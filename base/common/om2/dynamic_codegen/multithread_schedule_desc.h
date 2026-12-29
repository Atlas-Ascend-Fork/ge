/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef BASE_COMMON_OM2_DYNAMIC_CODEGEN_MULTITHREAD_SCHEDULE_DESC_H_
#define BASE_COMMON_OM2_DYNAMIC_CODEGEN_MULTITHREAD_SCHEDULE_DESC_H_

#include "common/om2/dynamic_codegen/info_collect/program_info.h"
#include "graph/error_codes.h"
#include "common/om2/dynamic_runtime/multithread/om2_dyn_multithread_schedule.h"

namespace gert {
namespace om2 {
#if defined(__GNUC__)
#pragma GCC visibility push(hidden)
#endif
struct MultiThreadScheduleDescStorage {
  std::vector<::om2::multithread::InputRole> roles;
  std::vector<uint32_t> edges;
  std::vector<uint32_t> order;
  std::vector<::om2::multithread::InputIf> ifs;
  std::vector<::om2::multithread::InputAlternative> alternatives;
  std::vector<::om2::multithread::InputGroup> groups;
  std::vector<uint32_t> hold;
  uint32_t root_count = 0U;
  uint32_t common_edge_end = 0U;
  uint32_t hard_count = 0U;
  bool wide_edges = false;
  ::om2::multithread::Range hold_at_three;
  ::om2::multithread::Range hold_after_three;
  ::om2::multithread::MultiThreadScheduleDesc View(::om2::multithread::MultiThreadScheduleDescControl &control) const;
};

ge::graphStatus BuildMultiThreadScheduleDesc(const ProgramBlock &program, MultiThreadScheduleDescStorage &output);
#if defined(__GNUC__)
#pragma GCC visibility pop
#endif
}  // namespace om2
}  // namespace gert
#endif  // BASE_COMMON_OM2_DYNAMIC_CODEGEN_MULTITHREAD_SCHEDULE_DESC_H_
