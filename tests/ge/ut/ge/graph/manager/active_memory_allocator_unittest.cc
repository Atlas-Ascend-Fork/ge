/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include <memory>

#include "graph/anchor.h"
#include "graph/attr_value.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/node_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/tensor_utils.h"
#include "omg/omg_inner_types.h"

#include "macro_utils/dt_public_scope.h"
#include "common/mem_conflict_share_graph.h"
#include "graph/manager/mem_manager.h"
#include "graph/manager/active_memory_allocator.h"
#include "macro_utils/dt_public_unscope.h"

using namespace std;
using namespace testing;
using namespace ge;
using domi::GetContext;

class UtestActiveMemoryAllocatorTest : public testing::Test {
 protected:
  void SetUp() {}

  void TearDown() {}
};

TEST_F(UtestActiveMemoryAllocatorTest, RemoveAllocatorByDeviceId_Success) {
  auto allocator_origin = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(1, 0);
  auto allocator_new = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  EXPECT_NE(allocator_new, allocator_origin);
}

TEST_F(UtestActiveMemoryAllocatorTest, RemoveAllocatorByDeviceId_DeviceAbsent) {
  auto allocator_origin = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(1, 2);
  auto allocator_new = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  EXPECT_TRUE(allocator_new == allocator_origin);
}

TEST_F(UtestActiveMemoryAllocatorTest, RemoveAllocatorByDeviceId_SessionIdAbsent) {
  auto allocator_origin = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(2, 2);
  auto allocator_new = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  EXPECT_TRUE(allocator_new == allocator_origin);
}

TEST_F(UtestActiveMemoryAllocatorTest, RemoveAllocatorBySessionId_Success) {
  auto allocator_origin = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(1);
  auto allocator_new = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  EXPECT_NE(allocator_new, allocator_origin);
}

TEST_F(UtestActiveMemoryAllocatorTest, RemoveAllocatorBySessionId_SessionIdAbsent) {
  auto allocator_origin = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(2);
  auto allocator_new = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(1, 0);
  EXPECT_TRUE(allocator_new == allocator_origin);
}

TEST_F(UtestActiveMemoryAllocatorTest, FixedBaseExpandableAllocator_AllocFreeSuccess) {
  auto allocator = SessionMemAllocator<FixedBaseExpandableAllocator>::Instance().GetMemAllocator(1226, 0);
  auto block1 = allocator->Malloc(32 * 1024 * 1024);
  auto block2 = allocator->Malloc(50 * 1024 * 1024);
  auto block3 = allocator->Malloc(40 * 1024 * 1024);
  auto block4 = allocator->Malloc(60 * 1024 * 1024);
  ASSERT_NE(block1, nullptr);
  ASSERT_NE(block2, nullptr);
  ASSERT_NE(block3, nullptr);
  ASSERT_NE(block4, nullptr);
  allocator->Free(block1);
  allocator->Free(block2);
  allocator->Free(block3);
  allocator->Free(block4);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(1226);
}

namespace {
constexpr uint64_t kUtSharedPoolSessionId = 1228U;
constexpr size_t kUtSharedPoolPageSize = 8ULL * 1024ULL * 1024ULL;
constexpr size_t kUtSharedPoolFirstBlockSize = 4ULL * kUtSharedPoolPageSize + 4096ULL;
constexpr size_t kUtSharedPoolSecondBlockSize = kUtSharedPoolPageSize;
const std::string kUtSharedPoolPurpose = "feature map,used for op input and output";

// 加载一张 feature 图：两块内存，第二块紧接第一块，与第一块共用一个物理页
std::vector<uint8_t *> UtLoadSharedPoolFeature(const std::shared_ptr<ExpandableActiveMemoryAllocator> &allocator) {
  std::vector<uint8_t *> addrs;
  addrs.emplace_back(
      allocator->MallocMemory(kUtSharedPoolPurpose, static_cast<int64_t>(kUtSharedPoolFirstBlockSize), false));
  addrs.emplace_back(
      allocator->MallocMemory(kUtSharedPoolPurpose, static_cast<int64_t>(kUtSharedPoolSecondBlockSize), true));
  return addrs;
}

// 后加载的图与已加载的图共用内存块时，会重新绑定这些内存块的物理内存
void UtRebindSharedPoolFeature(ExpandableActiveMemoryAllocatorImp &physical_allocator,
                               const std::vector<uint8_t *> &addrs) {
  size_t reuse_size = 0U;
  (void)physical_allocator.MallocPhysicalMemory(kUtSharedPoolPurpose, addrs[0], kUtSharedPoolFirstBlockSize, reuse_size,
                                                true);
  (void)physical_allocator.MallocPhysicalMemory(kUtSharedPoolPurpose, addrs[1], kUtSharedPoolSecondBlockSize,
                                                reuse_size, true);
}

void UtRecycleSharedPoolFeature(ExpandableActiveMemoryAllocatorImp &physical_allocator,
                                const std::vector<uint8_t *> &addrs) {
  (void)physical_allocator.FreePhysicalMemory(addrs[0], kUtSharedPoolFirstBlockSize);
  (void)physical_allocator.FreePhysicalMemory(addrs[1], kUtSharedPoolSecondBlockSize);
}
}  // namespace

// 物理页池被 fixed 内存和 feature 内存共用。feature 虚拟地址释放时物理页池仍有使用者，记录表不会重置，
// 之前卸载图时残留的使用记录会留到物理页被重新使用。重新加载时申请应成功。
TEST_F(UtestActiveMemoryAllocatorTest, VaRecordDeletedWhenVaReleased) {
  InfoLog info_log;
  OptionSetter option_guarder({{"ge.exec.staticMemoryPolicy", "4"}});
  auto fixed_allocator =
      SessionMemAllocator<FixedBaseExpandableAllocator>::Instance().GetMemAllocator(kUtSharedPoolSessionId, 0U);
  auto feature_allocator =
      SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(kUtSharedPoolSessionId, 0U);
  ASSERT_NE(fixed_allocator, nullptr);
  ASSERT_NE(feature_allocator, nullptr);
  auto &physical_allocator = feature_allocator->GetPyhsicalMemoryAllocator();

  // 第 1 张图的 fixed 内存块直到最后才释放
  auto fixed_block1 = fixed_allocator->Malloc(kUtSharedPoolFirstBlockSize);
  ASSERT_NE(fixed_block1, nullptr);

  // 第 1 张图加载后被卸载：Recycle 后 feature 虚拟地址释放
  std::vector<uint8_t *> addrs1 = UtLoadSharedPoolFeature(feature_allocator);
  ASSERT_NE(addrs1[0], nullptr);
  ASSERT_NE(addrs1[1], nullptr);
  UtRecycleSharedPoolFeature(physical_allocator, addrs1);
  (void)feature_allocator->FreeMemory();

  // 第 2 张图加载，第 3 张图加载并与其共用内存块
  std::vector<uint8_t *> addrs2 = UtLoadSharedPoolFeature(feature_allocator);
  ASSERT_NE(addrs2[0], nullptr);
  ASSERT_NE(addrs2[1], nullptr);
  auto fixed_block3 = fixed_allocator->Malloc(kUtSharedPoolFirstBlockSize);
  ASSERT_NE(fixed_block3, nullptr);
  UtRebindSharedPoolFeature(physical_allocator, addrs2);

  // 第 3 张图卸载，feature 虚拟地址保留；随后第 2 张图卸载，feature 虚拟地址释放
  UtRecycleSharedPoolFeature(physical_allocator, addrs2);
  fixed_allocator->Free(fixed_block3);
  UtRecycleSharedPoolFeature(physical_allocator, addrs2);
  (void)feature_allocator->FreeMemory();

  // 重新加载第 1 张图，物理页被取出并绑定到新的虚拟地址
  std::vector<uint8_t *> addrs_reload = UtLoadSharedPoolFeature(feature_allocator);
  EXPECT_NE(addrs_reload[0], nullptr);
  EXPECT_NE(addrs_reload[1], nullptr);
  UtRecycleSharedPoolFeature(physical_allocator, addrs_reload);
  (void)feature_allocator->FreeMemory();

  fixed_allocator->Free(fixed_block1);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(kUtSharedPoolSessionId);
  SessionMemAllocator<FixedBaseExpandableAllocator>::Instance().RemoveAllocator(kUtSharedPoolSessionId);
}

namespace {
// 第 index 个虚拟页对应的物理页上的使用记录数量，该页未绑定物理页时为 0
size_t UtCountRecordsOnPage(const ExpandableActiveMemoryAllocatorImp &physical_allocator, const size_t index) {
  const auto handle = physical_allocator.physical_memorys_[index].handle;
  if (handle == nullptr) {
    return 0U;
  }
  return physical_allocator.physical_memory_allocator_->physical_memorys_[physical_allocator.HanleToIndex(handle)]
      .va_record_table.size();
}

// 物理页池中已经回到池里的物理页数量
size_t UtCountPooledPages(const ExpandableActiveMemoryAllocatorImp &physical_allocator) {
  size_t count = 0U;
  for (const auto &physical_memory : physical_allocator.physical_memory_allocator_->physical_memorys_) {
    if ((physical_memory.ref_count == 0U) && physical_memory.in_free_list) {
      count++;
    }
  }
  return count;
}

// 回到池里的物理页上残留的使用记录数量
size_t UtCountRecordsOnPooledPages(const ExpandableActiveMemoryAllocatorImp &physical_allocator) {
  size_t count = 0U;
  for (const auto &physical_memory : physical_allocator.physical_memory_allocator_->physical_memorys_) {
    if ((physical_memory.ref_count == 0U) && physical_memory.in_free_list) {
      count += physical_memory.va_record_table.size();
    }
  }
  return count;
}
}  // namespace

// 多张静态图共用一个内存块，所有图卸载后虚拟地址才释放。图 B 放进图 A 建立的内存块后卸载，此时图 A 还未执行。
// 图 B 结尾所在的页同时被图 A 使用，这一页不能随图 B 的卸载被回收：否则图 A 在该页上的使用记录会残留，
// 之后该物理页被取去绑定新的虚拟页时，加载图 C 的映射校验会失败。
TEST_F(UtestActiveMemoryAllocatorTest, TailPageKeptWhenStaticGraphsShareBlock) {
  InfoLog info_log;
  OptionSetter option_guarder({{"ge.exec.staticMemoryPolicy", "4"}});
  constexpr uint64_t kUtSessionId = 1229U;
  auto allocator = SessionMemAllocator<ActiveMemoryAllocator>::Instance().GetMemAllocator(kUtSessionId, 0U);
  ASSERT_NE(allocator, nullptr);
  auto &physical_allocator = allocator->expandable_memory_allocator_.GetPyhsicalMemoryAllocator();

  // 图 A：4 页 + 4096 字节，建立内存块
  LogicalMemorys memorys_a{LogicalMemoryBlock(0, kUtSharedPoolFirstBlockSize)};
  std::vector<std::pair<uint8_t *, size_t>> active_memorys_a;
  ASSERT_NE(allocator->MallocMemory(kUtSharedPoolPurpose, memorys_a, active_memorys_a, 0U), nullptr);

  // 图 B：3 页 + 8192 字节，放进同一内存块后卸载
  {
    LogicalMemorys memorys_b{LogicalMemoryBlock(0, 3 * kUtSharedPoolPageSize + 8192)};
    std::vector<std::pair<uint8_t *, size_t>> active_memorys_b;
    ASSERT_NE(allocator->MallocMemory(kUtSharedPoolPurpose, memorys_b, active_memorys_b, 0U), nullptr);
    allocator->Recycle(active_memorys_b);
    (void)allocator->FreeMemory(0U);
  }
  // 图 B 结尾所在的第 3 页仍被图 A 使用
  EXPECT_NE(physical_allocator.physical_memorys_[3].handle, nullptr);

  // 图 C：6 页，比内存块大，需要新的虚拟页，会用到物理页池里的页
  LogicalMemorys memorys_c{LogicalMemoryBlock(0, 6 * kUtSharedPoolPageSize)};
  std::vector<std::pair<uint8_t *, size_t>> active_memorys_c;
  ASSERT_NE(allocator->MallocMemory(kUtSharedPoolPurpose, memorys_c, active_memorys_c, 0U), nullptr);
  EXPECT_FALSE(physical_allocator.vapa_check_failed_);

  // 图 A 执行一次后再次绑定物理内存
  allocator->Recycle(active_memorys_a);
  EXPECT_EQ(allocator->MallocPhysicalMemory(kUtSharedPoolPurpose, active_memorys_a), SUCCESS);

  allocator->Recycle(active_memorys_a);
  allocator->Recycle(active_memorys_c);
  (void)allocator->FreeMemory(0U);
  (void)allocator->FreeMemory(0U);
  SessionMemAllocator<ActiveMemoryAllocator>::Instance().RemoveAllocator(kUtSessionId);
}

// 动态 shape 的变量内存逐块追加申请。前一块不在页边界结束时，后一块从该页中间开始，两块内存共用这一页。
TEST_F(UtestActiveMemoryAllocatorTest, BoundaryPageOfAppendedBlocksReleasedAfterAllFreed) {
  InfoLog info_log;
  OptionSetter option_guarder({{"ge.exec.staticMemoryPolicy", "4"}});
  constexpr uint64_t kUtSessionId = 1230U;
  const std::string purpose = "Auto malloc var and constant op memory";
  // fixed 内存块保留到变量内存释放之后，回到池中的物理页及其记录表才会保留下来
  auto fixed_allocator =
      SessionMemAllocator<FixedBaseExpandableAllocator>::Instance().GetMemAllocator(kUtSessionId, 0U);
  ASSERT_NE(fixed_allocator, nullptr);
  auto fixed_block = fixed_allocator->Malloc(4 * kUtSharedPoolPageSize);
  ASSERT_NE(fixed_block, nullptr);
  auto allocator = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(kUtSessionId, 0U);
  ASSERT_NE(allocator, nullptr);
  auto &physical_allocator = allocator->GetPyhsicalMemoryAllocator();

  auto addr1 = allocator->MallocMemory(purpose, static_cast<int64_t>(kUtSharedPoolFirstBlockSize), true);
  auto addr2 = allocator->MallocMemory(purpose, static_cast<int64_t>(kUtSharedPoolSecondBlockSize), true);
  ASSERT_NE(addr1, nullptr);
  ASSERT_NE(addr2, nullptr);
  ASSERT_EQ(addr2, addr1 + kUtSharedPoolFirstBlockSize);
  // 两块内存各引用一次共用的第 4 页
  EXPECT_EQ(physical_allocator.physical_memorys_[4].ref_count, 2U);
  EXPECT_EQ(UtCountRecordsOnPage(physical_allocator, 4U), 2U);

  // FreeMemory 释放虚拟地址后不再访问 physical_memorys_，它已被清空
  allocator->FreeMemory();
  // 6 页全部回到池中，页上没有残留的使用记录
  EXPECT_EQ(UtCountPooledPages(physical_allocator), 6U);
  EXPECT_EQ(UtCountRecordsOnPooledPages(physical_allocator), 0U);

  fixed_allocator->Free(fixed_block);
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(kUtSessionId);
  SessionMemAllocator<FixedBaseExpandableAllocator>::Instance().RemoveAllocator(kUtSessionId);
}

// 动态 shape 的缓存分配器释放内存时只减引用计数、不回收物理页，之后会在相同的虚拟地址上重新申请。
TEST_F(UtestActiveMemoryAllocatorTest, BoundaryPageOfBlocksKeptUntilLastReferenceReleased) {
  InfoLog info_log;
  OptionSetter option_guarder({{"ge.exec.staticMemoryPolicy", "4"}});
  constexpr uint64_t kUtSessionId = 1231U;
  const std::string purpose = "page caching";
  auto allocator = SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().GetMemAllocator(kUtSessionId, 0U);
  ASSERT_NE(allocator, nullptr);
  auto &physical_allocator = allocator->GetPyhsicalMemoryAllocator();

  auto addr1 = allocator->MallocMemory(purpose, static_cast<int64_t>(kUtSharedPoolFirstBlockSize), false);
  auto addr2 = allocator->MallocMemory(purpose, static_cast<int64_t>(kUtSharedPoolSecondBlockSize), true);
  ASSERT_NE(addr1, nullptr);
  ASSERT_NE(addr2, nullptr);
  ASSERT_EQ(addr2, addr1 + kUtSharedPoolFirstBlockSize);

  // 第一块释放后，共用的第 4 页仍被第二块引用；第二块也释放后，该页保留绑定，使用记录清空
  (void)physical_allocator.FreePhysicalMemory(addr1, kUtSharedPoolFirstBlockSize, true, false);
  EXPECT_EQ(physical_allocator.physical_memorys_[4].ref_count, 1U);
  EXPECT_EQ(UtCountRecordsOnPage(physical_allocator, 4U), 1U);
  (void)physical_allocator.FreePhysicalMemory(addr2, kUtSharedPoolSecondBlockSize, true, false);
  EXPECT_EQ(physical_allocator.physical_memorys_[4].ref_count, 0U);
  EXPECT_NE(physical_allocator.physical_memorys_[4].handle, nullptr);
  EXPECT_EQ(UtCountRecordsOnPage(physical_allocator, 4U), 0U);

  // 在相同的虚拟地址上重新申请两块内存
  size_t reuse_size = 0U;
  EXPECT_EQ(physical_allocator.MallocPhysicalMemory(purpose, addr1, kUtSharedPoolFirstBlockSize, reuse_size), SUCCESS);
  EXPECT_EQ(physical_allocator.MallocPhysicalMemory(purpose, addr2, kUtSharedPoolSecondBlockSize, reuse_size), SUCCESS);
  EXPECT_EQ(physical_allocator.physical_memorys_[4].ref_count, 2U);
  EXPECT_EQ(UtCountRecordsOnPage(physical_allocator, 4U), 2U);

  // 反序释放并回收：第二块释放后第 4 页仍被第一块引用，第一块释放后才回收
  (void)physical_allocator.FreePhysicalMemory(addr2, kUtSharedPoolSecondBlockSize);
  EXPECT_EQ(physical_allocator.physical_memorys_[4].ref_count, 1U);
  EXPECT_EQ(UtCountRecordsOnPage(physical_allocator, 4U), 1U);
  (void)physical_allocator.FreePhysicalMemory(addr1, kUtSharedPoolFirstBlockSize);
  EXPECT_EQ(physical_allocator.physical_memorys_[4].ref_count, 0U);
  EXPECT_EQ(physical_allocator.physical_memorys_[4].handle, nullptr);
  EXPECT_EQ(UtCountRecordsOnPooledPages(physical_allocator), 0U);

  allocator->FreeMemory();
  SessionMemAllocator<ExpandableActiveMemoryAllocator>::Instance().RemoveAllocator(kUtSessionId);
}

// 静态图执行前会重新绑定物理内存。图 B 执行过一次后，后加载的图 A 占住同一个内存块，图 B 再次执行前重新绑定时，
// 各物理页已被图 A 绑定，直接沿用，不算失败，中间页不增加引用计数。图 B 执行结束回收内存时，
// 中间页回到池中供其他图使用，页上没有残留的使用记录；图 B 结尾所在的页同时是图 A 的结尾页，
// 仍被图 A 引用，保持绑定。
TEST_F(UtestActiveMemoryAllocatorTest, BoundPagesReusedWhenStaticGraphsShareBlock) {
  InfoLog info_log;
  OptionSetter option_guarder({{"ge.exec.staticMemoryPolicy", "4"}});
  constexpr uint64_t kUtSessionId = 1232U;
  auto allocator = SessionMemAllocator<ActiveMemoryAllocator>::Instance().GetMemAllocator(kUtSessionId, 0U);
  ASSERT_NE(allocator, nullptr);
  auto &physical_allocator = allocator->expandable_memory_allocator_.GetPyhsicalMemoryAllocator();

  // 图 B：3 页 + 8192 字节，建立内存块，执行一次后回收
  LogicalMemorys memorys_b{LogicalMemoryBlock(0, 3 * kUtSharedPoolPageSize + 8192)};
  std::vector<std::pair<uint8_t *, size_t>> active_memorys_b;
  ASSERT_NE(allocator->MallocMemory(kUtSharedPoolPurpose, memorys_b, active_memorys_b, 0U), nullptr);
  allocator->Recycle(active_memorys_b);

  // 图 A：3 页 + 4096 字节，放进同一内存块，加载后尚未执行，4 个物理页都由图 A 绑定
  LogicalMemorys memorys_a{LogicalMemoryBlock(0, 3 * kUtSharedPoolPageSize + 4096)};
  std::vector<std::pair<uint8_t *, size_t>> active_memorys_a;
  ASSERT_NE(allocator->MallocMemory(kUtSharedPoolPurpose, memorys_a, active_memorys_a, 0U), nullptr);
  ASSERT_NE(physical_allocator.physical_memorys_[3].handle, nullptr);

  // 图 B 再次执行前重新绑定物理内存成功，随后按执行结束的方式回收图 B 的内存
  EXPECT_EQ(allocator->MallocPhysicalMemory(kUtSharedPoolPurpose, active_memorys_b), SUCCESS);
  allocator->Recycle(active_memorys_b);
  // 第 0~2 页回到池中，页上没有残留的使用记录
  for (size_t index = 0U; index <= 2U; ++index) {
    EXPECT_EQ(physical_allocator.physical_memorys_[index].handle, nullptr);
  }
  EXPECT_EQ(UtCountPooledPages(physical_allocator), 3U);
  EXPECT_EQ(UtCountRecordsOnPooledPages(physical_allocator), 0U);
  // 第 3 页仍被图 A 使用，保持绑定，页上只剩图 A 的使用记录
  EXPECT_NE(physical_allocator.physical_memorys_[3].handle, nullptr);
  EXPECT_EQ(physical_allocator.physical_memorys_[3].ref_count, 1U);
  EXPECT_EQ(UtCountRecordsOnPage(physical_allocator, 3U), 1U);

  // 图 A 回收后第 3 页也回到池中，页上没有残留的使用记录
  allocator->Recycle(active_memorys_a);
  EXPECT_EQ(UtCountPooledPages(physical_allocator), 4U);
  EXPECT_EQ(UtCountRecordsOnPooledPages(physical_allocator), 0U);

  (void)allocator->FreeMemory(0U);
  (void)allocator->FreeMemory(0U);
  SessionMemAllocator<ActiveMemoryAllocator>::Instance().RemoveAllocator(kUtSessionId);
}
