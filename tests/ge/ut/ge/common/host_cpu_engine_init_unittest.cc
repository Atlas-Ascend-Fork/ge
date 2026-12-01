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
#include <cstring>
#include <string>
#include <vector>
#include "securec.h"

#include "macro_utils/dt_public_scope.h"
#include "host_cpu_engine/host_cpu_engine.h"
#include "macro_utils/dt_public_unscope.h"
#include "depends/mmpa/src/mmpa_stub.h"
#include "register/host_cpu_context.h"

namespace ge {
namespace {
enum class InitCase {
  kSuccess,
  kMissingRouter,
  kMissingSymbol,
  kInitFailure,
  kMissingOps,
  kOpsOpenFailure,
  kMissingOpsAndRouter,
  kOpsOpenFailureAndRouter
};
std::vector<std::string> events;
InitCase init_case = InitCase::kSuccess;

int32_t RouterInitialize(const char *host_cpu_dir) {
  EXPECT_NE(host_cpu_dir, nullptr);
  events.emplace_back("router-init");
  return init_case == InitCase::kInitFailure ? -1 : 0;
}

Status LegacyInitialize(const HostCpuContext &) {
  events.emplace_back("legacy-init");
  return SUCCESS;
}

class InitMmpaStub : public MmpaStubApiGe {
 public:
  void *DlOpen(const char *file_name, int32_t mode) override {
    const std::string path(file_name);
    if (path.find("libops_host_cpu.so") != std::string::npos) {
      events.emplace_back("ops-open");
      EXPECT_NE(mode & MMPA_RTLD_GLOBAL, 0);
      return (init_case == InitCase::kOpsOpenFailure || init_case == InitCase::kOpsOpenFailureAndRouter) ? nullptr
                                                                                                         : &ops_handle_;
    }
    if (path.find("libopconstant_folding.so") != std::string::npos) {
      events.emplace_back("router-open");
      EXPECT_EQ(mode & MMPA_RTLD_GLOBAL, 0);
      return (init_case == InitCase::kMissingRouter || init_case == InitCase::kMissingOpsAndRouter ||
              init_case == InitCase::kOpsOpenFailureAndRouter)
                 ? nullptr
                 : &router_handle_;
    }
    return &folding_handle_;
  }

  void *DlSym(void *handle, const char *func_name) override {
    const std::string name(func_name);
    if (name == "ConstantFoldingInitialize") {
      EXPECT_EQ(handle, &router_handle_);
      return init_case == InitCase::kMissingSymbol ? nullptr : reinterpret_cast<void *>(&RouterInitialize);
    }
    if (name == "Initialize") {
      EXPECT_EQ(handle, &ops_handle_);
      return reinterpret_cast<void *>(&LegacyInitialize);
    }
    return nullptr;
  }

  int32_t DlClose(void *) override {
    return 0;
  }

  int32_t RealPath(const CHAR *path, CHAR *resolved, INT32 size) override {
    if ((init_case == InitCase::kMissingOps || init_case == InitCase::kMissingOpsAndRouter) &&
        (std::string(path).find("libops_host_cpu.so") != std::string::npos)) {
      return EN_ERROR;
    }
    if (std::strlen(path) >= static_cast<size_t>(size)) {
      return EN_ERROR;
    }
    return memcpy_s(resolved, static_cast<size_t>(size), path, std::strlen(path) + 1U) == EOK ? EN_OK : EN_ERROR;
  }

 private:
  char ops_handle_ = 0;
  char router_handle_ = 0;
  char folding_handle_ = 0;
};

class HostCpuEngineInitTest : public testing::TestWithParam<InitCase> {
 protected:
  void SetUp() override {
    events.clear();
    init_case = GetParam();
    MmpaStub::GetInstance().SetImpl(std::make_shared<InitMmpaStub>());
  }

  void TearDown() override {
    MmpaStub::GetInstance().Reset();
  }
};

TEST_P(HostCpuEngineInitTest, PreservesLoadOrderAndDefersLegacyInitializer) {
  HostCpuEngine engine;
  ASSERT_EQ(engine.Initialize("/hostcpu-init-test"), SUCCESS);
  std::vector<std::string> expected;
  if (GetParam() != InitCase::kMissingOps && GetParam() != InitCase::kMissingOpsAndRouter) {
    expected.emplace_back("ops-open");
  }
  expected.emplace_back("router-open");
  if ((GetParam() != InitCase::kMissingRouter) && (GetParam() != InitCase::kMissingSymbol) &&
      (GetParam() != InitCase::kMissingOpsAndRouter) && (GetParam() != InitCase::kOpsOpenFailureAndRouter)) {
    expected.emplace_back("router-init");
  }
  if ((GetParam() == InitCase::kMissingRouter) || (GetParam() == InitCase::kMissingSymbol) ||
      (GetParam() == InitCase::kInitFailure)) {
    expected.emplace_back("legacy-init");
  }
  EXPECT_EQ(events, expected);
  const auto retained_handles = engine.lib_handles_.size();
  EXPECT_EQ(engine.Initialize("/hostcpu-init-test"), SUCCESS);
  EXPECT_EQ(events, expected);
  EXPECT_EQ(engine.lib_handles_.size(), retained_handles);
}

INSTANTIATE_TEST_SUITE_P(Compatibility, HostCpuEngineInitTest,
                         testing::Values(InitCase::kSuccess, InitCase::kMissingRouter, InitCase::kMissingSymbol,
                                         InitCase::kInitFailure, InitCase::kMissingOps, InitCase::kOpsOpenFailure,
                                         InitCase::kMissingOpsAndRouter, InitCase::kOpsOpenFailureAndRouter));
}  // namespace
}  // namespace ge
