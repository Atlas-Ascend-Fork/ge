/**
 * Copyright (c) 2026 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_OM2_PROGRAM_BODY_RECLAIM_TESTS_H_
#define GE_TESTS_OM2_PROGRAM_BODY_RECLAIM_TESTS_H_

TEST_F(ProgramBodyCodegenUT, SubmissionAllocatorRejectsUnexpectedSizesAndRetainsAcceptedBlockUntilDrain) {
  D5AllocatorProbe probe;
  D5ExternalAllocator allocator(probe);
  const std::array<size_t, 4U> rejected{
      {0U, d5_fixture::kAllocationBytes - 1U, d5_fixture::kAllocationBytes + 1U, SIZE_MAX}};
  for (const auto bytes : rejected) {
    SCOPED_TRACE(bytes);
    EXPECT_EQ(allocator.Malloc(bytes), nullptr);
    EXPECT_TRUE(probe.retired.empty());
    EXPECT_EQ(probe.external_frees.load(), 0U);
  }
  auto *block = allocator.Malloc(d5_fixture::kAllocationBytes);
  ASSERT_NE(block, nullptr);
  EXPECT_NE(block->GetAddr(), nullptr);
  EXPECT_EQ(block->GetSize(), d5_fixture::kAllocationBytes);
  block->Free();
  ASSERT_EQ(probe.retired.size(), 1U);
  EXPECT_EQ(probe.retired.front(), block);
  EXPECT_EQ(probe.external_frees.load(), 1U);
  // No workers run in this boundary test, so the host can safely drain the logical Free cache.
  probe.DrainRetired();
  EXPECT_TRUE(probe.retired.empty());
  EXPECT_EQ(probe.external_frees.load(), 1U);
}

void PrepareD5So(bool alias, ProgramVariantsCodegenResult &generated, GertModelDataFile &so) {
  const auto option = DualOption(alias ? "submission_alias_source" : "submission_hbm_source");
  ProgramVariants variants;
  variants.serial = d5_fixture::Program(alias);
  variants.multithread = std::make_unique<ProgramInfo>(variants.serial);
  ASSERT_EQ(ClassifyKernelTask("Om2D5Launch", 3U), ExecTaskType::LAUNCH);
  ASSERT_EQ(ClassifyKernelTask("FreeMemoryHoldAddr", 3U), ExecTaskType::MEMORY);
  ASSERT_EQ(ProgramBodyCodegen().Generate(variants, option, generated), ge::SUCCESS);
  // Execute the emitted production sources without schedule or runtime-state injection.
  ASSERT_NO_FATAL_FAILURE(CompileDualFixture(generated, option, so));
}

void CheckSubmissionFailures(ge::om2_test::GeneratedModelRunner &runner, D5AllocatorProbe &probe,
                             void *external_allocator) {
  // The real internal MEMORY TLS wait must stop physical reclamation when Launch fails, then reset next round.
  probe.Reset(true, true);
  EXPECT_NE(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(probe.observes.load(), 1U);
  EXPECT_EQ(probe.reclaim_ready.load(), 0U);
  EXPECT_EQ(probe.syncs.load(), 0U);
  probe.Reset(true, true);
  GertModelRunConfig external_failure;
  external_failure.external_allocator = external_allocator;
  EXPECT_NE(runner.Run(external_failure), ACL_SUCCESS);
  EXPECT_EQ(probe.external_frees.load(), 1U);
  EXPECT_EQ(probe.external_reclaims.load(), 0U);
  EXPECT_EQ(probe.retired.size(), 1U);  // Still owned after abort; Run has now joined the pool.
  probe.Reset(true);
  EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
  EXPECT_EQ(probe.violations.load(), 0U);
}

TEST_F(ProgramBodyCodegenUT, SubmissionProtocolUsesInternalFallbackAndCooperatingExternalAllocator) {
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
  const ge::om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  ProgramVariantsCodegenResult generated;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(PrepareD5So(false, generated, so));
  D5AllocatorProbe probe;
  auto a = std::make_shared<D5ExternalAllocator>(probe);
  auto b = std::make_shared<D5ExternalAllocator>(probe);
  Allocators external_a, external_b, empty;
  std::shared_ptr<ge::Allocator> a_base = a, b_base = b;
  ASSERT_EQ(external_a.SetAllocator(kOnDeviceHbm, 0U, a_base), ge::SUCCESS);
  ASSERT_EQ(external_b.SetAllocator(kOnDeviceHbm, 0U, b_base), ge::SUCCESS);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &probe;
  dynamic.exec_const_data = generated.exec_const_blob.data();
  dynamic.exec_const_size = generated.exec_const_blob.size();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  const std::array<void *, 5U> allocators{{nullptr, &external_a, nullptr, &empty, &external_b}};
  for (auto *allocator : allocators) {
    SCOPED_TRACE(allocator);
    probe.Reset(true);
    GertModelRunConfig run;
    run.external_allocator = allocator;
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_TRUE(probe.on_worker);
    EXPECT_EQ(probe.captures.load(), 1U);
    EXPECT_EQ(probe.observes.load(), 1U);
    EXPECT_EQ(probe.violations.load(), 0U);
    if (allocator == nullptr || allocator == &empty) {
      EXPECT_EQ(probe.reclaim_ready.load(), 1U);
      EXPECT_GE(probe.syncs.load(), 1U);
      EXPECT_EQ(probe.external_frees.load(), 0U);
    } else {
      EXPECT_EQ(probe.external_frees.load(), 1U);
      EXPECT_EQ(probe.external_reclaims.load(), 1U);
      EXPECT_TRUE(probe.retired.empty());
    }
  }
  ASSERT_NO_FATAL_FAILURE(CheckSubmissionFailures(runner, probe, &external_a));
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, SubmissionProtocolRetainsInitExternalAllocatorAcrossRunFallback) {
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
  const ge::om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  ProgramVariantsCodegenResult generated;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(PrepareD5So(false, generated, so));
  D5AllocatorProbe probe;
  std::shared_ptr<ge::Allocator> allocator = std::make_shared<D5ExternalAllocator>(probe);
  Allocators external, empty;
  ASSERT_EQ(external.SetAllocator(kOnDeviceHbm, 0U, allocator), ge::SUCCESS);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &probe;
  dynamic.exec_const_data = generated.exec_const_blob.data();
  dynamic.exec_const_size = generated.exec_const_blob.size();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  load.external_allocator = &external;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  for (void *run_allocator :
       {static_cast<void *>(nullptr), static_cast<void *>(&empty), static_cast<void *>(nullptr)}) {
    probe.Reset(true);
    GertModelRunConfig run;
    run.external_allocator = run_allocator;
    ASSERT_EQ(runner.Run(run), ACL_SUCCESS);
    EXPECT_EQ(probe.violations.load(), 0U);
    EXPECT_EQ(probe.external_frees.load(), 1U);
  }
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

TEST_F(ProgramBodyCodegenUT, SubmissionProtocolKeepsInternalReclaimWaitThroughL2Alias) {
  const ge::om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "3");
  const ge::om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  ProgramVariantsCodegenResult generated;
  GertModelDataFile so;
  ASSERT_NO_FATAL_FAILURE(PrepareD5So(true, generated, so));
  D5AllocatorProbe probe;
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(so)) << runner.Error();
  GertModelDynamicLoadConfig dynamic;
  dynamic.rt_session = &probe;
  dynamic.exec_const_data = generated.exec_const_blob.data();
  dynamic.exec_const_size = generated.exec_const_blob.size();
  GertModelLoadConfig load;
  load.dynamic_config = &dynamic;
  ASSERT_EQ(runner.Load(load), ACL_SUCCESS);
  for (size_t round = 0U; round < 2U; ++round) {
    probe.Reset(true);
    EXPECT_EQ(runner.Run(GertModelRunConfig{}), ACL_SUCCESS);
    EXPECT_EQ(probe.violations.load(), 0U);
    EXPECT_EQ(probe.observes.load(), 1U);
  }
  EXPECT_EQ(runner.Unload(), ACL_SUCCESS);
}

#endif  // GE_TESTS_OM2_PROGRAM_BODY_RECLAIM_TESTS_H_
