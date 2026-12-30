/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <limits>
#include <memory>
#include <gtest/gtest.h>
#include <dlfcn.h>
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/graph_utils.h"
#include "es_ge_test_ops_c.h"
#include "faker/space_registry_faker.h"
#include "graph/utils/tensor_adapter.h"
#include "common/env_path.h"
#include "common/topo_checker.h"
#include "ge_graph_dsl/graph_dsl.h"
#include "graph/optimize/symbolic/codegen/guard_codegen.h"
#include "attribute_group/attr_group_shape_env.h"
#include "graph/symbolizer/symbolic.h"
#include "graph/utils/attr_utils.h"
#include "common/share_graph.h"
#include "graph/optimize/symbolic/shape_env_guarder.h"
#include "compiler/graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_inference.h"
#include "compiler/graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_symbolizer.h"
#include "compiler/graph/optimize/symbolic/infer_symbolic_shape/symbolic_infer_util.h"
#include "depends/mmpa/src/mmpa_stub.h"
#include "graph/symbolizer/guard_dfx_context.h"
#include "graph/ge_local_context.h"

namespace ge {
class GuardCodeGenUT : public testing::Test {
 public:
  void SetUp() override {
    const auto env_ptr = getenv("LD_PRELOAD");
    if (env_ptr != nullptr) {
      env = env_ptr;
      unsetenv("LD_PRELOAD");
    }
    auto ascend_install_path = EnvPath().GetAscendInstallPath();
    setenv("ASCEND_OPP_PATH", (ascend_install_path + "/opp").c_str(), 1);
    setenv("LD_LIBRARY_PATH", (ascend_install_path + "/runtime/lib64").c_str(), 1);
    graph_ = EsCreateGraphBuilder("Hello");
  }

  void TearDown() override {
    EsDestroyGraphBuilder(graph_);
    graph_ = nullptr;
    unsetenv("ASCEND_OPP_PATH");
    unsetenv("LD_LIBRARY_PATH");
    if (!env.empty()) {
      setenv("LD_PRELOAD", env.c_str(), 1);
    }
  }

  EsCGraphBuilder *graph_{nullptr};
  std::string env;
};
int memfd_create(const char *name, unsigned int flags) {
  return syscall(__NR_memfd_create, name, flags);
}

class ScopedHostEnv {
 public:
  ScopedHostEnv(const std::string &host_env_os, const std::string &host_env_cpu) {
    old_graph_options_ = GetThreadLocalContext().GetAllGraphOptions();
    std::map<std::string, std::string> options_map = old_graph_options_;
    options_map[OPTION_HOST_ENV_OS] = host_env_os;
    options_map[OPTION_HOST_ENV_CPU] = host_env_cpu;
    (void)GetThreadLocalContext().SetGraphOption(options_map);
  }
  ~ScopedHostEnv() {
    (void)GetThreadLocalContext().SetGraphOption(old_graph_options_);
  }

 private:
  std::map<std::string, std::string> old_graph_options_;
};

TEST_F(GuardCodeGenUT, GenGuardCodeAndSimpleTest) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol3 = attr->CreateSymbol(7, MakeShared<InputShapeSource>(1, 0));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 1));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 2));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 3));
  EXPECT_SYMBOL_EQ(symbol0, symbol4);
  EXPECT_SYMBOL_NE(symbol1, symbol2);
  EXPECT_SYMBOL_LE(sym::Max(symbol0, symbol5), sym::Min(symbol6, Symbol(8)));
  EXPECT_SYMBOL_LT(sym::Pow(symbol1, sym::Rational(1, 2)), symbol3);
  EXPECT_SYMBOL_GE(sym::Pow(symbol4 + symbol5, Symbol(2)), sym::Ceiling(symbol3));
  EXPECT_SYMBOL_GT(sym::Abs(symbol0 - symbol6), sym::Log(Symbol(1)));

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 检查生成的代码
  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);

  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());

  char so_path[128];
  // 通过/proc访问文件描述符对应的"文件"
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);

  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  // 传入合法参数，校验返回值成功
  void *func = dlsym(handle, "GuardCheckFunc");

  gert::Tensor tensor0 = {{{3, 4, 5}, {3, 4, 5}},                      // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  gert::Tensor tensor1 = {{{7, 3, 4, 5}, {7, 3, 4, 5}},                // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  std::vector<gert::Tensor *> inputs;
  inputs.emplace_back(&tensor0);
  inputs.emplace_back(&tensor1);
  char_t reason[1024];
  bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  EXPECT_EQ(ret, true);
  // 传入非法参数，校验返回值失败
  inputs[0]->MutableOriginShape().SetDim(1, 81);
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  EXPECT_EQ(ret, false);
  std::string reason1(reason);
  EXPECT_NE(reason1.find("Check Symbol Check Expression: ExpectLt(Sqrt(s1), s3)"), std::string::npos);
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GenGuardCodeWithValue) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(12, MakeShared<InputValueElementSource>(0, 0, DT_INT32));
  auto symbol1 = attr->CreateSymbol(15, MakeShared<InputValueElementSource>(1, 0, DT_INT32));
  auto symbol2 = attr->CreateSymbol(18, MakeShared<InputValueElementSource>(2, 0, DT_INT32));

  auto symbol3 = attr->CreateSymbol(7, MakeShared<InputShapeSource>(3, 0));
  auto symbol4 = attr->CreateSymbol(12, MakeShared<InputShapeSource>(3, 1));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(3, 2));
  auto symbol6 = attr->CreateSymbol(20, MakeShared<InputShapeSource>(3, 3));
  EXPECT_SYMBOL_EQ(symbol0, symbol4);
  EXPECT_SYMBOL_NE(symbol1, symbol2);
  EXPECT_SYMBOL_LE(sym::Min(symbol6, Symbol(8)), sym::Max(symbol0, symbol1));
  EXPECT_SYMBOL_LT(sym::Pow(symbol1, sym::Rational(1, 2)), symbol3);
  EXPECT_SYMBOL_GE(sym::Pow(symbol4 + symbol5, Symbol(2)), sym::Ceiling(symbol3));
  EXPECT_SYMBOL_GT(sym::Abs(symbol0 - symbol6), sym::Log(Symbol(1)));

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 检查生成的代码
  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);

  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());

  char so_path[128];
  // 通过/proc访问文件描述符对应的"文件"
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);

  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  // 传入合法参数，校验返回值成功
  void *func = dlsym(handle, "GuardCheckFunc");
  std::vector<int32_t> data_value0{12, 4, 5};
  std::vector<int32_t> data_value1{15, 5, 6};
  std::vector<int32_t> data_value2{18, 6, 7};

  gert::Tensor tensor0 = {{{3}, {3}},                          // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnHost,                       // placement
                          ge::DT_INT32,                        // data type
                          reinterpret_cast<void *>(data_value0.data()),
                          nullptr};
  gert::Tensor tensor1 = {{{3}, {3}},                          // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnHost,                       // placement
                          ge::DT_INT32,                        // data type
                          reinterpret_cast<void *>(data_value1.data()),
                          nullptr};
  gert::Tensor tensor2 = {{{3}, {3}},                          // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnHost,                       // placement
                          ge::DT_INT32,                        // data type
                          reinterpret_cast<void *>(data_value2.data()),
                          nullptr};
  gert::Tensor tensor3 = {{{7, 12, 4, 20}, {7, 12, 4, 20}},            // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0,
                          nullptr};
  std::vector<gert::Tensor *> inputs;
  inputs.emplace_back(&tensor0);
  inputs.emplace_back(&tensor1);
  inputs.emplace_back(&tensor2);
  inputs.emplace_back(&tensor3);
  char_t reason[1024];
  bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 4, reason, 1024);
  EXPECT_EQ(ret, true);
  // 传入非法参数，校验返回值失败
  std::vector<int32_t> data_value_invalid{13, 4, 5};
  inputs[0]->SetData(gert::TensorData(data_value_invalid.data(), nullptr, 12, gert::kOnHost));
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 4, reason, 1024);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  EXPECT_EQ(ret, false);
  std::string reason1(reason);
  EXPECT_NE(reason1.find("Check Symbol Check Expression: ExpectEq(s0, s4)"), std::string::npos);
  close(so_fd);
  dlclose(handle);
}
TEST_F(GuardCodeGenUT, GenGuardCodeFloat) {
  // dlog_setlevel(0, 1, 0);
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  EXPECT_SYMBOL_EQ(Symbol(28), sym::Floor(Symbol(84) / Symbol(3)) * sym::Rational(1, 3) * symbol0);

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 检查生成的代码
  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);

  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());

  char so_path[128];
  // 通过/proc访问文件描述符对应的"文件"
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);

  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  // 传入合法参数，校验返回值成功
  void *func = dlsym(handle, "GuardCheckFunc");
  std::vector<int32_t> data_value0{3, 4, 5};

  gert::Tensor tensor0 = {{{3}, {3}},                          // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnHost,                       // placement
                          ge::DT_INT32,                        // data type
                          reinterpret_cast<void *>(data_value0.data()),
                          nullptr};

  std::vector<gert::Tensor *> inputs;
  inputs.emplace_back(&tensor0);
  char_t reason[1024];
  bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 4, reason, 1024);
  EXPECT_EQ(ret, true);
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, FloorOfRationalIntegerGuardPreservesExactShape) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  const auto channel = attr->CreateSymbol(1433, MakeShared<InputShapeSource>(0, 0));
  EXPECT_SYMBOL_EQ(Symbol(1433) * sym::Floor(sym::Rational(1, 1433) * channel), channel);

  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  std::string buffer;
  ASSERT_TRUE(AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer));

  const int so_fd = memfd_create("libguard_exact_division.so", 0);
  ASSERT_GE(so_fd, 0);
  ASSERT_EQ(write(so_fd, buffer.c_str(), buffer.size()), static_cast<ssize_t>(buffer.size()));
  char so_path[128];
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  auto func = reinterpret_cast<GuardCheckFunc>(dlsym(handle, "GuardCheckFunc"));
  ASSERT_NE(func, nullptr);

  gert::Tensor tensor = {
      {{1433}, {1433}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, nullptr};
  std::vector<gert::Tensor *> inputs{&tensor};
  char_t reason[1024] = {0};
  EXPECT_TRUE(func(inputs.data(), inputs.size(), reason, sizeof(reason))) << reason;

  tensor.MutableOriginShape().SetDim(0, 1432);
  EXPECT_FALSE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GenGuardCodeWithInvalidIncludePath) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);

  class MockMmpaRealPath : public ge::MmpaStubApiGe {
   public:
    int32_t RealPath(const CHAR *path, CHAR *realPath, INT32 realPathLen) override {
      // 1. 检查输入参数合法性
      if (path == nullptr || realPath == nullptr || realPathLen <= 0) {
        return EN_INVALID_PARAM;  // 假设 EN_INVALID_PARAM 是预定义错误码
      }

      // 2. 计算 path 的长度（不含终止符）
      size_t path_len = strlen(path);

      // 3. 检查目标缓冲区是否足够容纳路径（含终止符）
      if (static_cast<size_t>(realPathLen) < path_len + 1) {
        return EN_ERROR;  // 缓冲区不足
      }

      // 4. 直接拷贝 path 到 realPath
      strncpy(realPath, path, realPathLen);
      realPath[realPathLen - 1] = '\0';  // 确保终止符

      return EN_OK;
    };
  };
  MmpaStub::GetInstance().SetImpl(std::make_shared<MockMmpaRealPath>());
  // 根据guard生成代码
  setenv("ASCEND_OPP_PATH", ";", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  setenv("ASCEND_OPP_PATH", "rm -rf ./;", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  setenv("ASCEND_OPP_PATH", "$", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  setenv("ASCEND_OPP_PATH", "bash;", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  setenv("ASCEND_OPP_PATH", "\\", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  setenv("ASCEND_OPP_PATH", "/usr/local/../sal/da/", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 默认会带有../include，此时由于RealPath打桩了，不会实际调用realpath，路径中包含.. ，所以也是非法的
  setenv("ASCEND_OPP_PATH", "/usr/local/./sal/da/", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  setenv("ASCEND_OPP_PATH", "/usr/local//sal/da/", 1);
  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 切换回RealPath实际实现，就不会有..，所以路径是合法的
  MmpaStub::GetInstance().SetImpl(std::make_shared<MmpaStubApiGe>());
  auto ascend_install_path = EnvPath().GetAscendInstallPath();
  setenv("ASCEND_OPP_PATH", (ascend_install_path + "/opp").c_str(), 1);
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  unsetenv("ASCEND_OPP_PATH");
}

TEST_F(GuardCodeGenUT, Guard_Miss_Has_Dfx_Info_When_Set_Guard_Context) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  GuardDfxContext dfx_context("Test Dfx For UT");
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol3 = attr->CreateSymbol(7, MakeShared<InputShapeSource>(1, 0));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 1));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 2));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 3));
  EXPECT_SYMBOL_EQ(symbol0, symbol4);

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 检查生成的代码
  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);

  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());

  char so_path[128];
  // 通过/proc访问文件描述符对应的"文件"
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);

  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  // 传入合法参数，校验返回值成功
  void *func = dlsym(handle, "GuardCheckFunc");

  gert::Tensor tensor0 = {{{2, 4, 5}, {2, 4, 5}},                      // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  gert::Tensor tensor1 = {{{7, 3, 4, 5}, {7, 3, 4, 5}},                // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  std::vector<gert::Tensor *> inputs;
  inputs.emplace_back(&tensor0);
  inputs.emplace_back(&tensor1);
  char_t reason[1024];
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");

  EXPECT_EQ(ret, false);
  std::string reason1(reason);
  EXPECT_NE(reason1.find("Check Symbol Check Expression: ExpectEq(s0, s4)"), std::string::npos);
  EXPECT_NE(reason1.find("Context Info: Test Dfx For UT missed"), std::string::npos);
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, Guard_Miss_Has_No_Dfx_Info_When_Clear_Guard_Context) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);

  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol3 = attr->CreateSymbol(7, MakeShared<InputShapeSource>(1, 0));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 1));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 2));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 3));
  {
    GuardDfxContext dfx_context("Test Dfx For UT");
    EXPECT_SYMBOL_EQ(symbol0, symbol4);
  }
  EXPECT_SYMBOL_EQ(symbol1, symbol5);
  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 检查生成的代码
  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);

  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());

  char so_path[128];
  // 通过/proc访问文件描述符对应的"文件"
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);

  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  // 传入合法参数，校验返回值成功
  void *func = dlsym(handle, "GuardCheckFunc");

  gert::Tensor tensor0 = {{{3, 4, 5}, {3, 4, 5}},                      // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  gert::Tensor tensor1 = {{{7, 3, 3, 5}, {7, 3, 3, 5}},                // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  std::vector<gert::Tensor *> inputs;
  inputs.emplace_back(&tensor0);
  inputs.emplace_back(&tensor1);
  char_t reason[1024];
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");

  EXPECT_EQ(ret, false);
  std::string reason1(reason);
  EXPECT_NE(reason1.find("Check Symbol Check Expression: ExpectEq(s1, s5)"), std::string::npos);
  EXPECT_EQ(reason1.find("Context Info: Test Dfx For UT missed"), std::string::npos);

  inputs[0]->MutableOriginShape().SetDim(0, 81);  // 构造第一个guard失败，仍然有dfx
  char_t reason0[1024];
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason0, 1024);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  EXPECT_EQ(ret, false);
  std::string reason2(reason0);
  EXPECT_NE(reason2.find("Check Symbol Check Expression: ExpectEq(s0, s4)"), std::string::npos);
  EXPECT_NE(reason2.find("Context Info: Test Dfx For UT missed"), std::string::npos);

  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, Guard_Miss_Has_New_Dfx_Info_When_Set_Guard_Context_Twice) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  GuardDfxContext dfx_context("Test Dfx For UT");
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol3 = attr->CreateSymbol(7, MakeShared<InputShapeSource>(1, 0));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 1));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 2));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 3));
  EXPECT_SYMBOL_EQ(symbol0, symbol4);

  GuardDfxContext dfx_context1("Test Dfx For UT Second");
  EXPECT_SYMBOL_EQ(symbol1, symbol5);

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  // 检查生成的代码
  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);

  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());

  char so_path[128];
  // 通过/proc访问文件描述符对应的"文件"
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);

  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  // 传入合法参数，校验返回值成功
  void *func = dlsym(handle, "GuardCheckFunc");

  gert::Tensor tensor0 = {{{2, 4, 5}, {2, 4, 5}},                      // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  gert::Tensor tensor1 = {{{7, 3, 4, 5}, {7, 3, 4, 5}},                // shape
                          {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
                          gert::kOnDeviceHbm,                          // placement
                          ge::DT_FLOAT16,                              // data type
                          (void *)0x0};
  std::vector<gert::Tensor *> inputs;
  inputs.emplace_back(&tensor0);
  inputs.emplace_back(&tensor1);
  char_t reason[1024];
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");

  EXPECT_EQ(ret, false);
  std::string reason1(reason);
  EXPECT_NE(reason1.find("Check Symbol Check Expression: ExpectEq(s0, s4)"), std::string::npos);
  EXPECT_NE(reason1.find("Context Info: Test Dfx For UT missed"), std::string::npos);

  inputs[0]->MutableOriginShape().SetDim(0, 3);
  inputs[0]->MutableOriginShape().SetDim(1, 3);  // 构造第二个guard miss
  char_t reason0[1024];
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason0, 1024);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  EXPECT_EQ(ret, false);
  std::string reason2(reason0);
  EXPECT_NE(reason2.find("Check Symbol Check Expression: ExpectEq(s1, s5)"), std::string::npos);
  EXPECT_NE(reason2.find("Context Info: Test Dfx For UT Second missed"), std::string::npos);

  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GuardCodegen_GetGuardCompiler_NativeCpuFallbackToGcc) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  EXPECT_SYMBOL_EQ(symbol0, symbol1);

#if defined(__x86_64__) || defined(__amd64__)
  ScopedHostEnv scoped_env("linux", "x86_64");
#elif defined(__aarch64__) || defined(__arm64__)
  ScopedHostEnv scoped_env("linux", "aarch64");
#else
  ScopedHostEnv scoped_env("linux", "");
#endif

  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);
  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());
  char so_path[128];
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  void *func = dlsym(handle, "GuardCheckFunc");
  gert::Tensor tensor0 = {
      {{3, 3}, {3, 3}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT16, (void *)0x0};
  gert::Tensor tensor1 = {
      {{3, 3}, {3, 3}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT16, (void *)0x0};
  std::vector<gert::Tensor *> inputs;
  inputs.emplace_back(&tensor0);
  inputs.emplace_back(&tensor1);
  char_t reason[1024];
  bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  EXPECT_EQ(ret, true);
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GuardCodegen_GetGuardCompiler_CrossCompileFail) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 1));
  EXPECT_SYMBOL_EQ(symbol0, symbol1);

#if defined(__x86_64__) || defined(__amd64__)
  ScopedHostEnv scoped_env("linux", "aarch64");
#elif defined(__aarch64__) || defined(__arm64__)
  GTEST_SKIP() << "Cross-compile test not applicable on native aarch64";
#else
  ScopedHostEnv scoped_env("linux", "aarch64");
#endif

  EXPECT_NE(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
}

TEST_F(GuardCodeGenUT, GuardCheck_Int64MaxSentinelNotOverflow) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto dim = attr->CreateSymbol(64, MakeShared<InputShapeSource>(0, 0));
  auto offset = attr->CreateSymbol(516, MakeShared<InputValueElementSource>(1, 0, ge::DT_INT64));
  EXPECT_TRUE(EXPECT_SYMBOL_LT(dim * Symbol(7) - offset, Symbol(std::numeric_limits<int64_t>::max())));
  ASSERT_EQ(attr->GetAllSymbolCheckInfos().size(), 1UL);

  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);
  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());
  char so_path[128];
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  void *func = dlsym(handle, "GuardCheckFunc");
  ASSERT_NE(func, nullptr);

  gert::Tensor tensor0 = {{{64, 2048}, {64, 2048}},            // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnDeviceHbm,                  // placement
                          ge::DT_FLOAT16,                      // data type
                          (void *)0x0};
  std::vector<int64_t> offset_value{516};
  gert::Tensor tensor1 = {{{1}, {1}},                          // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnHost,                       // placement
                          ge::DT_INT64,                        // data type
                          offset_value.data(),
                          nullptr};
  std::vector<gert::Tensor *> inputs{&tensor0, &tensor1};
  char_t reason[1024] = {0};
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
  const bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), inputs.size(), reason, sizeof(reason));
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  EXPECT_EQ(ret, true) << reason;
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GuardCheck_Int64MaxSentinelNotFalseMatch) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto dim = attr->CreateSymbol(64, MakeShared<InputShapeSource>(0, 0));
  auto limit = attr->CreateSymbol(516, MakeShared<InputShapeSource>(0, 1));
  ASSERT_EQ(attr->AppendSymbolCheckInfo(sym::Lt(dim + Symbol(std::numeric_limits<int64_t>::max()), limit)),
            ge::GRAPH_SUCCESS);
  const auto checks = attr->GetAllSymbolCheckInfos();
  ASSERT_EQ(checks.size(), 1UL);
  bool expected = true;
  ASSERT_TRUE(checks[0].expr.Subs({{dim, Symbol(64)}, {limit, Symbol(516)}}).GetConstValue(expected));
  ASSERT_FALSE(expected);

  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);
  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());
  char so_path[128];
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  void *func = dlsym(handle, "GuardCheckFunc");
  ASSERT_NE(func, nullptr);

  gert::Tensor tensor0 = {{{64, 516}, {64, 516}},              // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnDeviceHbm,                  // placement
                          ge::DT_FLOAT16,                      // data type
                          (void *)0x0};
  std::vector<gert::Tensor *> inputs{&tensor0};
  char_t reason[1024] = {0};
  const bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), inputs.size(), reason, sizeof(reason));
  EXPECT_FALSE(ret);
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GuardCheck_RuntimeEvalConsistentWithCompileTime) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  const std::vector<int64_t> kBaseDims = {64, 516, 64, 516, 63, 1, 64, 516, 64};
  std::vector<Expression> dims;
  for (size_t i = 0UL; i < kBaseDims.size(); ++i) {
    dims.emplace_back(attr->CreateSymbol(kBaseDims[i], MakeShared<InputShapeSource>(0, i)));
  }
  auto value = attr->CreateSymbol(1000, MakeShared<InputValueElementSource>(1, 0, ge::DT_INT64));
  auto rank = attr->CreateSymbol(static_cast<int64_t>(kBaseDims.size()), MakeShared<InputRankSource>(0));
  const auto int64_max = Symbol(std::numeric_limits<int64_t>::max());
  const std::vector<Expression> checks = {sym::Lt(dims[0] * Symbol(7) - dims[1], int64_max),
                                          sym::Lt(dims[3], dims[2] * Symbol(7) + Symbol(372)),
                                          sym::Eq(sym::Ceiling(dims[4] * sym::Rational(1, 7)), Symbol(9)),
                                          sym::Le(sym::Max(dims[6], dims[7]), sym::Min(dims[7], int64_max)),
                                          sym::Lt(value + dims[8], Symbol(2048)),
                                          sym::Lt(Symbol(1), rank)};
  for (size_t i = 0UL; i < checks.size(); ++i) {
    ASSERT_EQ(attr->AppendSymbolCheckInfo(checks[i], "guard_consistency", static_cast<int64_t>(i)), ge::GRAPH_SUCCESS);
  }
  std::vector<Expression> recorded(checks.size());
  for (const auto &info : attr->GetAllSymbolCheckInfos()) {
    ASSERT_GE(info.line, 0L);
    ASSERT_LT(info.line, static_cast<int64_t>(checks.size()));
    recorded[static_cast<size_t>(info.line)] = info.expr;
  }

  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  std::string buffer;
  AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer);
  int so_fd = memfd_create("libdemo.so", 0);
  write(so_fd, buffer.c_str(), buffer.size());
  char so_path[128];
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  void *func = dlsym(handle, "GuardCheckFunc");
  ASSERT_NE(func, nullptr);

  gert::Tensor tensor0 = {{{64, 516, 64, 516, 63, 1, 64, 516, 64}, {64, 516, 64, 516, 63, 1, 64, 516, 64}},  // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},                                                // format
                          gert::kOnDeviceHbm,  // placement
                          ge::DT_FLOAT16,      // data type
                          (void *)0x0};
  std::vector<int64_t> value_elements{1000};
  gert::Tensor tensor1 = {{{1}, {1}},                          // shape
                          {ge::FORMAT_ND, ge::FORMAT_ND, {}},  // format
                          gert::kOnHost,                       // placement
                          ge::DT_INT64,                        // data type
                          value_elements.data(),
                          nullptr};
  std::vector<gert::Tensor *> inputs{&tensor0, &tensor1};

  const auto evaluate = [&dims, &value, &rank, &kBaseDims](const Expression &expr,
                                                           const std::vector<int64_t> &dim_values,
                                                           const int64_t value_element) {
    std::vector<std::pair<Expression, Expression>> subs;
    for (size_t i = 0UL; i < dims.size(); ++i) {
      subs.emplace_back(dims[i], Symbol(dim_values[i]));
    }
    subs.emplace_back(value, Symbol(value_element));
    subs.emplace_back(rank, Symbol(static_cast<int64_t>(kBaseDims.size())));
    bool expected = false;
    EXPECT_TRUE(expr.Subs(subs).GetConstValue(expected));
    return expected;
  };
  struct Run {
    size_t failed_check;
    int64_t dim_idx;
    int64_t dim_value;
    int64_t value_element;
  };
  const std::vector<Run> runs = {{checks.size(), -1L, 0L, 1000L},
                                 {1UL, 3L, 1000L, 1000L},
                                 {2UL, 4L, 64L, 1000L},
                                 {3UL, 6L, 600L, 1000L},
                                 {4UL, -1L, 0L, 2000L}};
  for (const auto &run : runs) {
    std::vector<int64_t> current_dims = kBaseDims;
    if (run.dim_idx >= 0L) {
      current_dims[static_cast<size_t>(run.dim_idx)] = run.dim_value;
    }
    for (size_t i = 0UL; i < current_dims.size(); ++i) {
      inputs[0]->MutableOriginShape().SetDim(i, current_dims[i]);
    }
    value_elements[0] = run.value_element;
    inputs[1]->SetData(gert::TensorData(value_elements.data(), nullptr, sizeof(int64_t), gert::kOnHost));

    for (size_t i = 0UL; i < checks.size(); ++i) {
      EXPECT_EQ(evaluate(recorded[i], current_dims, run.value_element), i != run.failed_check) << "check " << i;
    }
    char_t reason[1024] = {0};
    setenv("ASCEND_GLOBAL_LOG_LEVEL", "0", 1);
    const bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), inputs.size(), reason, sizeof(reason));
    unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
    if (run.failed_check == checks.size()) {
      EXPECT_TRUE(ret) << reason;
      continue;
    }
    EXPECT_FALSE(ret);
    const std::string reason_str(reason);
    const size_t colon = reason_str.find(':');
    const size_t bracket = reason_str.find(']');
    ASSERT_LT(colon, bracket);
    EXPECT_EQ(std::stoll(reason_str.substr(colon + 1UL, bracket - colon - 1UL)),
              static_cast<int64_t>(run.failed_check));
  }
  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GuardGen_DeduplicatesIdenticalExprAcrossCheckAndAssert) {
  // slow_test_limit = 2000，包含 1 次 Guard SO g++ 编译。
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  const auto s0 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 0));
  ASSERT_EQ(attr->AppendSymbolCheckInfo(sym::Eq(s0, s1), "dup_check_a.cc", 101L), GRAPH_SUCCESS);
  ASSERT_EQ(attr->AppendSymbolCheckInfo(sym::Eq(s0, s1), "dup_check_b.cc", 202L), GRAPH_SUCCESS);
  ASSERT_EQ(attr->AppendSymbolAssertInfo(sym::Eq(s0, s1), "dup_assert_c.cc", 303L), GRAPH_SUCCESS);

  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), GRAPH_SUCCESS);
  std::string buffer;
  ASSERT_TRUE(AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer));
  EXPECT_NE(buffer.find("dup_check_a.cc:101"), std::string::npos);
  EXPECT_EQ(buffer.find("dup_check_b.cc:202"), std::string::npos);
  EXPECT_EQ(buffer.find("dup_assert_c.cc:303"), std::string::npos);

  const int so_fd = memfd_create("libdup_guard.so", 0);
  ASSERT_GE(so_fd, 0);
  ASSERT_EQ(write(so_fd, buffer.data(), buffer.size()), static_cast<ssize_t>(buffer.size()));
  char so_path[128] = {0};
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  auto func = reinterpret_cast<GuardCheckFunc>(dlsym(handle, "GuardCheckFunc"));
  ASSERT_NE(func, nullptr);

  gert::Tensor t0 = {{{4}, {4}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, nullptr};
  gert::Tensor t1 = {{{4}, {4}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, nullptr};
  std::vector<gert::Tensor *> inputs{&t0, &t1};
  char_t reason[1024] = {0};
  EXPECT_TRUE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));

  // source index 1 is out of range when num_tensors is 1; the second tensor must not be read.
  reason[0] = '\0';
  EXPECT_FALSE(func(inputs.data(), 1U, reason, sizeof(reason)));
  EXPECT_NE(std::string(reason).find("ExpectEq(s0, s1)"), std::string::npos);

  t1.MutableOriginShape().SetDim(0, 5);
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  EXPECT_FALSE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));
  EXPECT_NE(std::string(reason).find("dup_check_a.cc:101"), std::string::npos);

  reason[0] = '\0';
  setenv("ASCEND_GLOBAL_LOG_LEVEL", "3", 1);
  EXPECT_FALSE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  EXPECT_NE(std::string(reason).find("dup_check_a.cc:101"), std::string::npos);

  close(so_fd);
  dlclose(handle);
}

TEST_F(GuardCodeGenUT, GuardGen_EmptyAndShortCircuitStackCheck) {
  // slow_test_limit = 3000，包含 2 次 Guard SO g++ 编译。
  // 1. Empty guard set compiles cleanly and returns true without heap allocations.
  {
    GuardCodegen codegen;
    auto empty_graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
    auto compute_graph = GraphUtilsEx::GetComputeGraph(*empty_graph);
    auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
    ASSERT_NE(attr, nullptr);
    ShapeEnvGuarder guard(attr);
    ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), GRAPH_SUCCESS);

    std::string buffer;
    ASSERT_TRUE(AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer));
    const int so_fd = memfd_create("libempty_guard.so", 0);
    ASSERT_GE(so_fd, 0);
    ASSERT_EQ(write(so_fd, buffer.data(), buffer.size()), static_cast<ssize_t>(buffer.size()));
    char so_path[128] = {0};
    snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
    void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(handle, nullptr);
    auto func = reinterpret_cast<GuardCheckFunc>(dlsym(handle, "GuardCheckFunc"));
    ASSERT_NE(func, nullptr);
    char_t reason[1024] = {0};
    EXPECT_TRUE(func(nullptr, 0U, reason, sizeof(reason)));
    close(so_fd);
    dlclose(handle);
  }

  // 2. Multiple guards short-circuit on the first failing guard in check order.
  {
    GuardCodegen codegen;
    EsCGraphBuilder *sc_builder = EsCreateGraphBuilder("Sc");
    GE_MAKE_GUARD(destroy_sc_builder, [sc_builder]() { EsDestroyGraphBuilder(sc_builder); });
    auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(sc_builder)));
    auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
    auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
    ASSERT_NE(attr, nullptr);
    ShapeEnvGuarder guard(attr);
    const auto s0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
    const auto s1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
    ASSERT_EQ(attr->AppendSymbolCheckInfo(sym::Eq(s0, Symbol(3)), "sc_first.cc", 11L), GRAPH_SUCCESS);
    ASSERT_EQ(attr->AppendSymbolCheckInfo(sym::Eq(s1, Symbol(4)), "sc_second.cc", 22L), GRAPH_SUCCESS);
    ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), GRAPH_SUCCESS);

    std::string buffer;
    ASSERT_TRUE(AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer));
    const int so_fd = memfd_create("libsc_guard.so", 0);
    ASSERT_GE(so_fd, 0);
    ASSERT_EQ(write(so_fd, buffer.data(), buffer.size()), static_cast<ssize_t>(buffer.size()));
    char so_path[128] = {0};
    snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
    void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
    ASSERT_NE(handle, nullptr);
    auto func = reinterpret_cast<GuardCheckFunc>(dlsym(handle, "GuardCheckFunc"));
    ASSERT_NE(func, nullptr);

    gert::Tensor t0 = {{{9, 9}, {9, 9}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, nullptr};
    std::vector<gert::Tensor *> inputs{&t0};
    char_t reason[1024] = {0};
    // Both fail: must report the first guard (sorted canonical order in set).
    EXPECT_FALSE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));
    EXPECT_NE(std::string(reason).find("sc_first.cc:11"), std::string::npos);

    t0.MutableOriginShape().SetDim(0, 3);
    reason[0] = '\0';
    // Only second fails: must report sc_second.cc:22.
    EXPECT_FALSE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));
    EXPECT_NE(std::string(reason).find("sc_second.cc:22"), std::string::npos);

    t0.MutableOriginShape().SetDim(1, 4);
    EXPECT_TRUE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));

    close(so_fd);
    dlclose(handle);
  }
}

TEST_F(GuardCodeGenUT, ReshapeDivisibilityGuardPreservesExactShapeForPrime41) {
  GuardCodegen codegen;
  auto graph = std::unique_ptr<Graph>(reinterpret_cast<Graph *>(EsBuildGraphAndReset(graph_)));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*graph);
  auto attr = compute_graph->template GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);

  const Symbol s0 = attr->CreateSymbol(41, MakeShared<InputShapeSource>(0, 0));
  gert::SymbolShape input_shape;
  input_shape.AppendDim(s0);
  input_shape.AppendDim(Symbol(1));
  gert::SymbolTensor shape_tensor;
  SymbolicInferUtil::SetSymbolicValues(shape_tensor, {Symbol(41), Symbol(-1)});
  std::vector<Expression> out_dims;
  ASSERT_EQ(InferReshapeDims(input_shape, shape_tensor, out_dims), ge::GRAPH_SUCCESS);

  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
  std::string buffer;
  ASSERT_TRUE(AttrUtils::GetStr(compute_graph, "_guard_check_so_data", buffer));

  const int so_fd = memfd_create("libguard_reshape_prime41.so", 0);
  ASSERT_GE(so_fd, 0);
  ASSERT_EQ(write(so_fd, buffer.data(), buffer.size()), static_cast<ssize_t>(buffer.size()));
  char so_path[128] = {0};
  snprintf_s(so_path, sizeof(so_path), sizeof(so_path), "/proc/self/fd/%d", so_fd);
  void *handle = dlopen(so_path, RTLD_NOW | RTLD_LOCAL);
  ASSERT_NE(handle, nullptr);
  auto func = reinterpret_cast<GuardCheckFunc>(dlsym(handle, "GuardCheckFunc"));
  ASSERT_NE(func, nullptr);

  gert::Tensor tensor = {
      {{41, 1}, {41, 1}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, gert::kOnDeviceHbm, ge::DT_FLOAT, nullptr};
  std::vector<gert::Tensor *> inputs{&tensor};
  char_t reason[1024] = {0};
  EXPECT_TRUE(func(inputs.data(), inputs.size(), reason, sizeof(reason))) << reason;

  tensor.MutableOriginShape().SetDim(0, 40);
  reason[0] = '\0';
  EXPECT_FALSE(func(inputs.data(), inputs.size(), reason, sizeof(reason)));

  close(so_fd);
  dlclose(handle);
}
}  // namespace ge
