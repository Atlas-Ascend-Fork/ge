/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef OM2_DYN_MULTITHREAD_SCHEDULE_H_
#define OM2_DYN_MULTITHREAD_SCHEDULE_H_

#include <cstddef>
#include <cstdint>
#include <vector>

namespace om2 {
namespace multithread {
constexpr uint32_t kInvalidIndex = UINT32_MAX;
constexpr size_t kMaxOm2Workers = 256U;

template <typename T>
struct ArrayView {
  const T *data = nullptr;
  size_t count = 0U;
  const T &operator[](size_t index) const {
    return data[index];
  }
  const T *begin() const {
    return data;
  }
  const T *end() const {
    return count == 0U ? data : data + count;
  }
  size_t size() const {
    return count;
  }
  bool empty() const {
    return count == 0U;
  }
};

struct Range {
  uint32_t offset = 0U;
  uint32_t count = 0U;
};

enum class WorkerType : uint8_t { NORMAL = 0U, MEMORY = 1U, LAUNCH = 2U };
struct Alternative {
  uint32_t selector_value = kInvalidIndex;
  uint32_t region_index = kInvalidIndex;
};
enum class BuildStatus : uint8_t { kOk, kUnsupported };
struct Diagnostic {
  const char *reason = nullptr;
};

enum class ScheduleOp : uint32_t { kWait, kRunKernel, kRunIsland, kRunKernelImpl, kRunBranchDispatch };
struct ScheduleRow {
  ScheduleOp op = ScheduleOp::kWait;
  uint32_t a = 0U;  // Wait source lane, kernel, root step, or dispatch index.
  uint32_t b = 0U;  // Required wait progress, or successful Free's submission requirement.
  uint32_t c = 0U;  // Wait diagnostic ID, or successful execution's observed publication.
};
static_assert(sizeof(ScheduleRow) == 16U, "MT rows must contain four 32-bit fields");
struct BranchDispatch {
  uint32_t root_step_index;
  uint32_t condition_region_index;
  uint32_t selector_chain_index;
  size_t selector_worker_index;
  uint32_t enter_progress;
  size_t exit_progress_offset;
  size_t branch_offset_index;
  Range alternatives;
};
struct MultiThreadSchedule {
  std::vector<uint32_t> worker_types;
  size_t launch_worker_index = 0U;
  std::vector<ScheduleRow> rows;
  std::vector<size_t> worker_offsets;  // N + 1 entries covering the root rows.
  std::vector<size_t> branch_offsets;  // Alternatives * N + 1, starting at the root end.
  std::vector<BranchDispatch> dispatches;
  std::vector<Alternative> alternatives;
  std::vector<uint32_t> exit_progress;  // N entries for each dispatch.
  std::vector<uint32_t> hold_overrides;
  size_t removed_launch_free_edges = 0U;
  size_t deferred_branch_free_edges = 0U;
  bool RequiresSubmissionWait() const {
    return removed_launch_free_edges != 0U || deferred_branch_free_edges != 0U;
  }
};
}  // namespace multithread
}  // namespace om2

namespace om2 {
template <typename T>
struct GeneratedArrayRef;
struct KernelDef;
using KernelArrayRef = GeneratedArrayRef<KernelDef>;
namespace multithread {
constexpr uint32_t kInputControlBit = 0x80000000U;
constexpr uint32_t kInputIndexMask = 0x3fffffffU;
constexpr uint32_t kAllInputModes = 7U;

enum class InputRole : uint8_t { kNormal = 0, kMemory = 1, kLaunch = 2, kMemoryExceptAt3 = 3 };
constexpr WorkerType InputWorkerRole(InputRole role, bool at_three) {
  return role == InputRole::kMemoryExceptAt3 ? (at_three ? WorkerType::NORMAL : WorkerType::MEMORY)
                                             : static_cast<WorkerType>(static_cast<uint8_t>(role));
}

// These endpoints have already been resolved against the compiler's graph.
enum class InputEndpoint : uint32_t { kKernel, kRootKernel, kRoot, kActiveExits };
enum class InputAction : uint32_t { kHardWait, kSubmit, kLaunchFreeAt3, kSkipAt3 };
constexpr uint32_t InputMode(size_t workers) {
  return workers == 2U ? 1U : (workers == 3U ? 2U : 4U);
}
struct InputIf {
  uint32_t condition_region;
  uint32_t selector_chain;
  uint32_t alternative_begin;
  uint32_t alternative_count;
  uint32_t dispatch_modes;
};
struct InputAlternative {
  uint32_t selector_value;
  uint32_t region;
  uint32_t member_begin;
  uint32_t member_count;
};
struct InputGroup {
  uint32_t edge_end;
  uint8_t action;
  uint8_t modes;
  uint8_t source_kind;
  uint8_t target_kind;
};
constexpr InputGroup kHardInputGroup{0U, static_cast<uint8_t>(InputAction::kHardWait), kAllInputModes,
                                     static_cast<uint8_t>(InputEndpoint::kKernel),
                                     static_cast<uint8_t>(InputEndpoint::kKernel)};
constexpr InputGroup kSubmitInputGroup{0U, static_cast<uint8_t>(InputAction::kSubmit), kAllInputModes,
                                       static_cast<uint8_t>(InputEndpoint::kKernel),
                                       static_cast<uint8_t>(InputEndpoint::kKernel)};
struct MultiThreadScheduleDescControl {
  ArrayView<uint32_t> order;
  ArrayView<InputIf> ifs;
  ArrayView<InputAlternative> alternatives;
  ArrayView<InputGroup> groups;
  ArrayView<uint32_t> hold;
  uint32_t root_count;
  uint32_t common_edge_end;
  Range hold_at_three;
  Range hold_after_three;
};
struct MultiThreadScheduleDesc {
  ArrayView<InputRole> roles;
  ArrayView<uint32_t> edges;
  const MultiThreadScheduleDescControl *control;
  uint32_t hard_count;
  bool wide_edges;
};
#if defined(__GNUC__)
#pragma GCC visibility push(hidden)
#endif
BuildStatus BuildMultiThreadSchedule(const MultiThreadScheduleDesc &input, const KernelArrayRef &main, size_t workers,
                                     MultiThreadSchedule &output, Diagnostic &diagnostic);
#if defined(__GNUC__)
#pragma GCC visibility pop
#endif
}  // namespace multithread
}  // namespace om2

#endif  // OM2_DYN_MULTITHREAD_SCHEDULE_H_
