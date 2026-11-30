/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "exec_const_packer.h"

#include <limits>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "securec.h"
#include "common/checker.h"

namespace gert {
namespace om2 {
namespace {
ge::graphStatus ReserveAligned(uint64_t size, uint64_t &end, uint64_t &offset) {
  constexpr uint64_t kPadding = kExecConstAlignment - 1U;
  constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
  GE_ASSERT_TRUE(size <= kMax - kPadding);
  const uint64_t aligned_size = (size + kPadding) & ~kPadding;
  GE_ASSERT_TRUE(aligned_size <= kMax - end);
  offset = end;
  end += aligned_size;
  return ge::GRAPH_SUCCESS;
}
}  // namespace

ge::graphStatus ExecConstPacker::Add(uint32_t chain_index, const void *data, uint64_t size, bool is_string) {
  GE_ASSERT_TRUE(chain_index != kInvalidProgramIndex, "Invalid exec const chain index");
  GE_ASSERT_TRUE(values_.count(chain_index) == 0U, "Duplicate exec const chain %u", chain_index);
  GE_ASSERT_TRUE(size == 0U || data != nullptr, "Missing exec const bytes for chain %u", chain_index);
  Value value{{}, is_string};
  GE_ASSERT_TRUE(size <= value.bytes.max_size());
  if (size != 0U) {
    value.bytes.assign(static_cast<const char *>(data), static_cast<size_t>(size));
  }
  values_.emplace(chain_index, std::move(value));
  return ge::GRAPH_SUCCESS;
}

ge::graphStatus ExecConstPacker::Finalize(ProgramInfo &program) const {
  std::vector<ExecConstEntry> entries;
  entries.reserve(values_.size());
  std::vector<uint8_t> blob;
  uint64_t blob_end = 0U;
  uint64_t arena_end = 0U;
  std::unordered_map<std::string_view, uint64_t> blob_offsets;
  std::unordered_map<std::string_view, uint64_t> string_offsets;
  for (const auto &item : values_) {
    const auto &value = item.second;
    const std::string_view bytes(value.bytes);
    ExecConstEntry entry;
    entry.chain_index = item.first;
    entry.size = bytes.size();
    entry.is_string = value.is_string;
    entry.is_inline = !entry.is_string && (entry.size <= sizeof(void *));
    if (!bytes.empty()) {
      const auto inserted = blob_offsets.emplace(bytes, blob_end);
      entry.blob_offset = inserted.first->second;
      if (inserted.second) {
        GE_ASSERT_GRAPH_SUCCESS(ReserveAligned(entry.size, blob_end, entry.blob_offset));
        GE_ASSERT_TRUE(blob_end <= blob.max_size());
        blob.resize(static_cast<size_t>(blob_end), 0U);
        GE_ASSERT_EOK(memcpy_s(blob.data() + entry.blob_offset, bytes.size(), bytes.data(), bytes.size()));
      }
    }
    if (entry.is_string) {
      const auto inserted = string_offsets.emplace(bytes, arena_end);
      entry.arena_offset = inserted.first->second;
      if (inserted.second) {
        uint64_t string_size = entry.size;
        if (bytes.empty() || (bytes.back() != '\0')) {
          GE_ASSERT_TRUE(string_size < std::numeric_limits<uint64_t>::max());
          ++string_size;
        }
        GE_ASSERT_GRAPH_SUCCESS(ReserveAligned(string_size, arena_end, entry.arena_offset));
      }
    } else if (!entry.is_inline) {
      GE_ASSERT_GRAPH_SUCCESS(ReserveAligned(entry.size, arena_end, entry.arena_offset));
    }
    entries.push_back(entry);
  }
  uint64_t hash = kExecConstHashBasis;
  for (const auto byte : blob) {
    hash = (hash ^ byte) * kExecConstHashPrime;
  }
  program.exec_const_entries = std::move(entries);
  program.exec_const_blob = std::move(blob);
  program.exec_const_hash = hash;
  program.exec_const_arena_size = arena_end;
  return ge::GRAPH_SUCCESS;
}
}  // namespace om2
}  // namespace gert
