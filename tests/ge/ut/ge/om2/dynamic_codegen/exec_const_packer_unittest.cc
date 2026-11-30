/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>

#include <limits>

#include "common/om2/dynamic_codegen/info_collect/exec_const_packer.h"

namespace gert {
namespace om2 {
namespace {
TEST(ExecConstPackerUT, EmptyProgramAndZeroSizeEntries) {
  ExecConstPacker packer;
  ProgramInfo program;
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  EXPECT_TRUE(program.exec_const_entries.empty());
  EXPECT_TRUE(program.exec_const_blob.empty());
  EXPECT_EQ(program.exec_const_hash, kExecConstHashBasis);
  EXPECT_EQ(program.exec_const_arena_size, 0U);

  ASSERT_EQ(packer.Add(0U, nullptr, 0U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(1U, nullptr, 0U, true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(2U, nullptr, 0U, true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  ASSERT_EQ(program.exec_const_entries.size(), 3U);
  EXPECT_TRUE(program.exec_const_entries[0].is_inline);
  EXPECT_FALSE(program.exec_const_entries[1].is_inline);
  EXPECT_TRUE(program.exec_const_entries[1].is_string);
  for (const auto &entry : program.exec_const_entries) {
    EXPECT_EQ(entry.size, 0U);
    EXPECT_EQ(entry.blob_offset, 0U);
    EXPECT_EQ(entry.arena_offset, 0U);
  }
  EXPECT_TRUE(program.exec_const_blob.empty());
  EXPECT_EQ(program.exec_const_hash, kExecConstHashBasis);
  EXPECT_EQ(program.exec_const_arena_size, 16U);
}

TEST(ExecConstPackerUT, PacksAndDeduplicatesBytesWithSeparateWritableSlots) {
  const char scalar[] = "12345678";
  const char text[] = "abc";
  const char binary[] = "abcdefghijklmnop";
  ExecConstPacker packer;
  ASSERT_EQ(packer.Add(8U, binary, 16U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(6U, text, sizeof(text), true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(3U, scalar, 8U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(1U, scalar, 1U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(2U, scalar, 4U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(7U, binary, 16U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(5U, text, sizeof(text), true), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(4U, text, sizeof(text), false), ge::GRAPH_SUCCESS);
  ProgramInfo program;
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  const auto &entries = program.exec_const_entries;
  ASSERT_EQ(entries.size(), 8U);
  const std::vector<uint64_t> blob_offsets{0U, 16U, 32U, 48U, 48U, 48U, 64U, 64U};
  const std::vector<uint64_t> arena_offsets{0U, 0U, 0U, 0U, 0U, 0U, 16U, 32U};
  for (size_t i = 0U; i < entries.size(); ++i) {
    SCOPED_TRACE(i);
    EXPECT_EQ(entries[i].chain_index, i + 1U);
    EXPECT_EQ(entries[i].blob_offset, blob_offsets[i]);
    EXPECT_EQ(entries[i].arena_offset, arena_offsets[i]);
    EXPECT_EQ(entries[i].is_inline, i < 4U);
    EXPECT_EQ(entries[i].is_string, i == 4U || i == 5U);
  }
  EXPECT_EQ(program.exec_const_arena_size, 48U);
  ASSERT_EQ(program.exec_const_blob.size(), 80U);
  const auto *blob = reinterpret_cast<const char *>(program.exec_const_blob.data());
  EXPECT_EQ(std::string(blob, 16U), std::string("1") + std::string(15U, '\0'));
  EXPECT_EQ(std::string(blob + 48U, sizeof(text)), std::string(text, sizeof(text)));
  EXPECT_EQ(std::string(blob + 64U, 16U), std::string(binary, 16U));
}

TEST(ExecConstPackerUT, LayoutAndHashAreIndependentOfAddOrder) {
  ExecConstPacker first;
  ExecConstPacker second;
  ASSERT_EQ(first.Add(1U, "b", 1U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(first.Add(0U, "a", 1U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(second.Add(0U, "a", 1U, false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(second.Add(1U, "b", 1U, false), ge::GRAPH_SUCCESS);
  ProgramInfo lhs;
  ProgramInfo rhs;
  ASSERT_EQ(first.Finalize(lhs), ge::GRAPH_SUCCESS);
  ASSERT_EQ(second.Finalize(rhs), ge::GRAPH_SUCCESS);
  EXPECT_EQ(lhs.exec_const_blob, rhs.exec_const_blob);
  EXPECT_EQ(lhs.exec_const_hash, rhs.exec_const_hash);
  EXPECT_EQ(lhs.exec_const_hash, 0x70792cf3cce3eda6ULL);
  EXPECT_EQ(lhs.exec_const_arena_size, rhs.exec_const_arena_size);
  ASSERT_EQ(lhs.exec_const_entries.size(), rhs.exec_const_entries.size());
  for (size_t i = 0U; i < lhs.exec_const_entries.size(); ++i) {
    EXPECT_EQ(lhs.exec_const_entries[i].chain_index, rhs.exec_const_entries[i].chain_index);
    EXPECT_EQ(lhs.exec_const_entries[i].blob_offset, rhs.exec_const_entries[i].blob_offset);
  }
}

TEST(ExecConstPackerUT, RejectsInvalidDuplicateMissingAndOversizedInputs) {
  ExecConstPacker packer;
  EXPECT_NE(packer.Add(kInvalidProgramIndex, nullptr, 0U, false), ge::GRAPH_SUCCESS);
  EXPECT_NE(packer.Add(0U, nullptr, 1U, false), ge::GRAPH_SUCCESS);
  EXPECT_NE(packer.Add(0U, "a", std::numeric_limits<uint64_t>::max(), false), ge::GRAPH_SUCCESS);
  ASSERT_EQ(packer.Add(0U, "a", 1U, false), ge::GRAPH_SUCCESS);
  EXPECT_NE(packer.Add(0U, "b", 1U, false), ge::GRAPH_SUCCESS);
  ProgramInfo program;
  ASSERT_EQ(packer.Finalize(program), ge::GRAPH_SUCCESS);
  ASSERT_EQ(program.exec_const_entries.size(), 1U);
  ASSERT_FALSE(program.exec_const_blob.empty());
  EXPECT_EQ(program.exec_const_blob[0], 'a');
}
}  // namespace
}  // namespace om2
}  // namespace gert
