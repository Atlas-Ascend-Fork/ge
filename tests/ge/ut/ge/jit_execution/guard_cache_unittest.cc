/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <memory>
#include <gtest/gtest.h>
#include <dlfcn.h>
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/graph_utils.h"
#include "es_ge_test_ops_c.h"
#include "faker/space_registry_faker.h"
#include "common/env_path.h"
#include "common/topo_checker.h"
#include "ge_graph_dsl/graph_dsl.h"
#include "graph/optimize/symbolic/codegen/guard_codegen.h"
#include "attribute_group/attr_group_shape_env.h"
#include "graph/symbolizer/symbolic.h"
#include "jit_execution/exe_points/guard_cache.h"
#include "compiler/graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_symbolizer.h"
#include "graph/optimize/symbolic/shape_env_guarder.h"
#include "stub/gert_runtime_stub.h"

namespace ge {
class GuardCacheUT : public testing::Test {
 public:
  // s0xs1 维度的张量  与  s2xs3的张量 且 s0>s2
  ComputeGraphPtr make_computer_graph1() {
    GuardCodegen codegen;
    auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph1_))));
    auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
    auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
    EXPECT_NE(attr, nullptr);
    ShapeEnvGuarder guard(attr);

    // s0xs1 维度的张量  与  s2xs3的张量 且 s0>s2
    auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
    auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));

    auto symbol2 = attr->CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));
    auto symbol3 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
    EXPECT_SYMBOL_GT(symbol0, symbol2);
    EXPECT_SYMBOL_EQ(symbol1, symbol3);

    // 根据guard生成代码
    EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
    return compute_graph;
  }

  // s0xs1 维度的张量  与  s2xs3的张量 且 s0=s2
  ComputeGraphPtr make_computer_graph2() {
    GuardCodegen codegen;
    auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph2_))));
    auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
    auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
    EXPECT_NE(attr, nullptr);
    ShapeEnvGuarder guard(attr);

    // s0xs1 维度的张量  与  s2xs3的张量 且 s0=s2
    auto symbol0 = attr->CreateSymbol(2, MakeShared<InputShapeSource>(0, 0));
    auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));

    auto symbol2 = attr->CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));
    auto symbol3 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
    EXPECT_SYMBOL_EQ(symbol0, symbol2);
    EXPECT_SYMBOL_EQ(symbol1, symbol3);

    // 根据guard生成代码
    EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
    return compute_graph;
  }

  // s0xs1 维度的张量  与  s2xs3的张量 且 s0<s2
  ComputeGraphPtr make_computer_graph3() {
    GuardCodegen codegen;
    auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph3_))));
    auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
    auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
    EXPECT_NE(attr, nullptr);
    ShapeEnvGuarder guard(attr);

    // s0xs1 维度的张量  与  s2xs3的张量 且 s0<s2
    auto symbol0 = attr->CreateSymbol(1, MakeShared<InputShapeSource>(0, 0));
    auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));

    auto symbol2 = attr->CreateSymbol(2, MakeShared<InputShapeSource>(1, 0));
    auto symbol3 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
    EXPECT_SYMBOL_LT(symbol0, symbol2);
    EXPECT_SYMBOL_EQ(symbol1, symbol3);

    // 根据guard生成代码
    EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);
    return compute_graph;
  }

  gert::Tensor make_tensor(const std::initializer_list<int64_t> &origin_shape) {
    return {{origin_shape, origin_shape},                // shape
            {ge::FORMAT_ND, ge::FORMAT_FRACTAL_NZ, {}},  // format
            gert::kOnDeviceHbm,                          // placement
            ge::DT_FLOAT16,                              // data type
            (void *)0x0};
  }

 protected:
  void SetUp() override {
    auto ascend_install_path = EnvPath().GetAscendInstallPath();
    setenv("ASCEND_OPP_PATH", (ascend_install_path + "/opp").c_str(), 1);
    setenv("LD_LIBRARY_PATH", (ascend_install_path + "/runtime/lib64").c_str(), 1);
    graph_ = EsCreateGraphBuilder("Hello");
    guardCheckCache_ = new GuardCheckCache(2, nullptr);
    const auto env_ptr = getenv("LD_PRELOAD");
    if (env_ptr != nullptr) {
      env = env_ptr;
      unsetenv("LD_PRELOAD");
    }
  }
  void TearDown() override {
    EsDestroyGraphBuilder(graph_);
    graph_ = nullptr;
    unsetenv("ASCEND_OPP_PATH");
    unsetenv("LD_LIBRARY_PATH");
    delete guardCheckCache_;
    if (!env.empty()) {
      setenv("LD_PRELOAD", env.c_str(), 1);
    }
  }
  EsCGraphBuilder *graph_{nullptr};
  EsCGraphBuilder *graph1_{nullptr};
  EsCGraphBuilder *graph2_{nullptr};
  EsCGraphBuilder *graph3_{nullptr};

  GuardCheckCache *guardCheckCache_{nullptr};
  std::string env;
};

TEST_F(GuardCacheUT, load_guard_check_func) {
  dlog_setlevel(0, 1, 0);

  GuardCodegen codegen;
  auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph_))));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  // 产生guard
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 0));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 2));
  EXPECT_SYMBOL_EQ(symbol0, symbol4);
  EXPECT_SYMBOL_EQ(symbol1, symbol5);
  EXPECT_SYMBOL_EQ(symbol2, symbol6);

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  gert::Tensor tensor0 = make_tensor({3, 2, 9});
  gert::Tensor tensor1 = make_tensor({3, 2, 9});
  std::vector<gert::Tensor> inputs;
  inputs.emplace_back(std::move(tensor0));
  inputs.emplace_back(std::move(tensor1));
  // char_t reason[1024];

  auto epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  if (!epm->Compiled()) {
    epm->SetCompiled(0, compute_graph);
  }
  EXPECT_EQ(epm->Compiled(), true);

  epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  EXPECT_EQ(epm->Compiled(), true);

  // bool ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  // EXPECT_EQ(ret, true);
  // 传入非法参数，校验返回值失败
  inputs[1].MutableOriginShape().SetDim(0, 10);
  // ret = reinterpret_cast<GuardCheckFunc>(func)(inputs.data(), 2, reason, 1024);
  epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  EXPECT_EQ(epm->Compiled(), false);
  // EXPECT_EQ(ret, false);
  // std::string reason1(reason);
  // EXPECT_NE(reason1.find("Check Symbol Check Expression: (s0 == s3) failed"), std::string::npos);
  // close(so_fd);
  // dlclose(handle);
  dlog_setlevel(0, 3, 0);
}

TEST_F(GuardCacheUT, CanonicalizedFalseGuardCausesRepeatedGepCreation) {
  GuardCodegen codegen;
  auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph_))));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  const auto s103 = attr->CreateSymbol(50, MakeShared<InputShapeSource>(0, 0));
  const auto s105 = attr->CreateSymbol(50, MakeShared<InputShapeSource>(1, 0));
  const auto s109 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(2, 0));
  ASSERT_TRUE(EXPECT_SYMBOL_EQ(Symbol(160) * s105, Symbol(32) * s103 * s109));
  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  std::vector<gert::Tensor> inputs;
  inputs.emplace_back(make_tensor({50}));
  inputs.emplace_back(make_tensor({50}));
  inputs.emplace_back(make_tensor({5}));
  GuardCheckCache cache(10, nullptr);
  auto *first = cache.FindOrCreateGuarded(inputs);
  ASSERT_NE(first, nullptr);
  ASSERT_TRUE(first->SetCompiled(0, compute_graph));

  uint32_t next_graph_id = 0;
  for (size_t i = 0; i < 2; ++i) {
    auto *gep = cache.FindOrCreateGuarded(inputs);
    ASSERT_NE(gep, nullptr);
    EXPECT_EQ(gep, first) << "Guard should hit after " << (i + 2) << " executions with identical inputs";
    if (gep != first) {
      ASSERT_TRUE(gep->SetCompiled(++next_graph_id, compute_graph));
    }
  }
  EXPECT_EQ(next_graph_id, 0U) << "Identical inputs should not create new GEPs";
}

TEST_F(GuardCacheUT, check_priority_feat) {
  dlog_setlevel(0, 1, 0);
  graph1_ = EsCreateGraphBuilder("Hello");
  graph2_ = EsCreateGraphBuilder("Hello");
  graph3_ = EsCreateGraphBuilder("Hello");
  auto computer_graph1 = make_computer_graph1();
  auto computer_graph2 = make_computer_graph2();
  auto computer_graph3 = make_computer_graph3();

  // 符合gep1的input
  auto input_for_gep1_0 = make_tensor({3, 2, 9});
  auto input_for_gep1_1 = make_tensor({2, 2, 9});
  std::vector<gert::Tensor> inputs_for_gep1;
  inputs_for_gep1.emplace_back(std::move(input_for_gep1_0));
  inputs_for_gep1.emplace_back(std::move(input_for_gep1_1));

  auto gep1 = new GuardedExecutionPoint(nullptr);
  gep1->SetCompiled(1, computer_graph1);
  guardCheckCache_->AddCompiledCompiledGraph(gep1);

  // 符合gep2的input
  auto input_for_gep2_0 = make_tensor({3, 2, 9});
  auto input_for_gep2_1 = make_tensor({3, 2, 9});
  std::vector<gert::Tensor> inputs_for_gep2;
  inputs_for_gep2.emplace_back(std::move(input_for_gep2_0));
  inputs_for_gep2.emplace_back(std::move(input_for_gep2_1));

  auto gep2 = new GuardedExecutionPoint(nullptr);
  gep2->SetCompiled(2, computer_graph2);
  guardCheckCache_->AddCompiledCompiledGraph(gep2);

  // 模拟被踩中多次
  guardCheckCache_->FindGuardedExecutionPoint(inputs_for_gep1);
  guardCheckCache_->FindGuardedExecutionPoint(inputs_for_gep1);
  auto gep_find = guardCheckCache_->FindGuardedExecutionPoint(inputs_for_gep1);
  EXPECT_EQ(gep_find->GetCompiledGraphId(), gep1->GetCompiledGraphId());
  EXPECT_EQ(gep_find->GetPriority(), 3);
  EXPECT_EQ(gep2->GetPriority(), 0);

  gep_find = guardCheckCache_->FindGuardedExecutionPointByCompiledGraphId(gep1->GetCompiledGraphId(), inputs_for_gep1);
  EXPECT_EQ(gep_find->GetPriority(), 4);

  EsDestroyGraphBuilder(graph1_);
  EsDestroyGraphBuilder(graph2_);
  EsDestroyGraphBuilder(graph3_);
  dlog_setlevel(0, 3, 0);
}

TEST_F(GuardCacheUT, check_aging_feat) {
  dlog_setlevel(0, 1, 0);
  graph1_ = EsCreateGraphBuilder("Hello");
  graph2_ = EsCreateGraphBuilder("Hello");
  graph3_ = EsCreateGraphBuilder("Hello");
  auto computer_graph1 = make_computer_graph1();
  auto computer_graph2 = make_computer_graph2();
  auto computer_graph3 = make_computer_graph3();

  // 符合gep1的input
  auto input_for_gep1_0 = make_tensor({3, 2, 9});
  auto input_for_gep1_1 = make_tensor({2, 2, 9});
  std::vector<gert::Tensor> inputs_for_gep1;
  inputs_for_gep1.emplace_back(std::move(input_for_gep1_0));
  inputs_for_gep1.emplace_back(std::move(input_for_gep1_1));

  auto gep1 = new GuardedExecutionPoint(nullptr);
  gep1->SetCompiled(1, computer_graph1);
  guardCheckCache_->AddCompiledCompiledGraph(gep1);

  // 符合gep2的input
  auto input_for_gep2_0 = make_tensor({3, 2, 9});
  auto input_for_gep2_1 = make_tensor({3, 2, 9});
  std::vector<gert::Tensor> inputs_for_gep2;
  inputs_for_gep2.emplace_back(std::move(input_for_gep2_0));
  inputs_for_gep2.emplace_back(std::move(input_for_gep2_1));

  auto gep2 = new GuardedExecutionPoint(nullptr);
  gep2->SetCompiled(2, computer_graph2);
  guardCheckCache_->AddCompiledCompiledGraph(gep2);
  // 模拟被踩中多次
  guardCheckCache_->FindGuardedExecutionPoint(inputs_for_gep1);
  guardCheckCache_->FindGuardedExecutionPoint(inputs_for_gep1);
  auto gep_find = guardCheckCache_->FindGuardedExecutionPoint(inputs_for_gep1);
  EXPECT_EQ(gep_find->GetCompiledGraphId(), gep1->GetCompiledGraphId());
  EXPECT_EQ(gep_find->GetPriority(), 3);
  EXPECT_EQ(gep2->GetPriority(), 0);

  // 构造一个全新用例且不满足任何cache保存的用例
  // 符合gep2的input
  auto input_for_gep3_0 = make_tensor({3, 2, 9});
  auto input_for_gep3_1 = make_tensor({4, 2, 9});
  std::vector<gert::Tensor> inputs_for_gep3;
  inputs_for_gep3.emplace_back(std::move(input_for_gep3_0));
  inputs_for_gep3.emplace_back(std::move(input_for_gep3_1));

  // 尝试加入第三个编译结果，期望将compute_Gprah_id 被
  auto gep3 = new GuardedExecutionPoint(nullptr);
  gep3->SetCompiled(3, computer_graph3);
  guardCheckCache_->AddCompiledCompiledGraph(gep3);

  const std::vector<std::unique_ptr<GuardedExecutionPoint>> &cache_model = guardCheckCache_->GetCache();
  for (const auto &item : cache_model) {
    EXPECT_NE(item->GetCompiledGraphId(), 2);
  }

  EsDestroyGraphBuilder(graph1_);
  EsDestroyGraphBuilder(graph2_);
  EsDestroyGraphBuilder(graph3_);
  dlog_setlevel(0, 3, 0);
}

TEST_F(GuardCacheUT, load_guard_check_func_always_true_when_no_guard_symbol) {
  dlog_setlevel(0, 1, 0);

  GuardCodegen codegen;
  auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph_))));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 0));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 2));

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  gert::Tensor tensor0 = make_tensor({3, 2, 9});
  gert::Tensor tensor1 = make_tensor({3, 2, 9});
  std::vector<gert::Tensor> inputs;
  inputs.emplace_back(std::move(tensor0));
  inputs.emplace_back(std::move(tensor1));

  auto epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  if (!epm->Compiled()) {
    epm->SetCompiled(0, compute_graph);
  }
  EXPECT_EQ(epm->Compiled(), true);

  epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  EXPECT_EQ(epm->Compiled(), true);

  // 修改不同的input
  inputs[1].MutableOriginShape().SetDim(0, 10);
  epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  EXPECT_EQ(epm->Compiled(), true);
  dlog_setlevel(0, 3, 0);
}

TEST_F(GuardCacheUT, gen_guard_func_verify_guard_num) {
  gert::GertRuntimeStub runtime_stub;
  runtime_stub.GetSlogStub().Clear();
  dlog_setlevel(0, 1, 0);

  GuardCodegen codegen;
  auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph_))));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 0));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 2));
  // 产生guard表达式
  EXPECT_SYMBOL_EQ(symbol0, symbol4);
  EXPECT_SYMBOL_EQ(symbol1, symbol5);
  EXPECT_SYMBOL_EQ(symbol2, symbol6);

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  auto find_log = runtime_stub.GetSlogStub().FindInfoLogEndsWith("GenCheckInfos, symbol_check_infos size: 3");
  EXPECT_TRUE(find_log > -1);
  dlog_setlevel(0, 3, 0);
}

TEST_F(GuardCacheUT, gen_guard_func_verify_compile_cost) {
  gert::GertRuntimeStub runtime_stub;
  runtime_stub.GetSlogStub().Clear();
  dlog_setlevel(0, 1, 0);

  GuardCodegen codegen;
  auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph_))));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 0));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 2));
  // 产生guard表达式
  EXPECT_SYMBOL_EQ(symbol0, symbol4);
  EXPECT_SYMBOL_EQ(symbol1, symbol5);
  EXPECT_SYMBOL_EQ(symbol2, symbol6);

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  auto find_log = runtime_stub.GetSlogStub().FindInfoLogEndsWith("The time cost of GuardCompile is");
  EXPECT_TRUE(find_log > -1);
  dlog_setlevel(0, 3, 0);
}

TEST_F(GuardCacheUT, gen_guard_func_verify_run_cost) {
  gert::GertRuntimeStub runtime_stub;
  runtime_stub.GetSlogStub().Clear();
  dlog_setlevel(0, 1, 0);

  GuardCodegen codegen;
  auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph_))));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  EXPECT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  auto symbol0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  auto symbol1 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(0, 1));
  auto symbol2 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(0, 2));
  auto symbol4 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 0));
  auto symbol5 = attr->CreateSymbol(4, MakeShared<InputShapeSource>(1, 1));
  auto symbol6 = attr->CreateSymbol(5, MakeShared<InputShapeSource>(1, 2));
  // 产生guard表达式
  EXPECT_SYMBOL_EQ(symbol0, symbol4);
  EXPECT_SYMBOL_EQ(symbol1, symbol5);
  EXPECT_SYMBOL_EQ(symbol2, symbol6);

  // 根据guard生成代码
  EXPECT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  gert::Tensor tensor0 = make_tensor({3, 2, 9});
  gert::Tensor tensor1 = make_tensor({3, 2, 9});
  std::vector<gert::Tensor> inputs;
  inputs.emplace_back(std::move(tensor0));
  inputs.emplace_back(std::move(tensor1));

  auto epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  if (!epm->Compiled()) {
    epm->SetCompiled(0, compute_graph);
  }
  EXPECT_EQ(epm->Compiled(), true);
  epm = guardCheckCache_->FindOrCreateGuarded(inputs);
  EXPECT_NE(epm, nullptr);
  EXPECT_EQ(epm->Compiled(), true);

  auto find_log = runtime_stub.GetSlogStub().FindInfoLogEndsWith("The time cost of GuardMatch is");
  EXPECT_TRUE(find_log > -1);
  dlog_setlevel(0, 3, 0);
}

TEST_F(GuardCacheUT, GuardGen_FullCacheMissLogsEventWithReasonAndShapes) {
  // slow_test_limit = 2000，包含 1 次 Guard SO g++ 编译。
  gert::GertRuntimeStub runtime_stub;
  runtime_stub.GetSlogStub().Clear();
  unsetenv("ASCEND_GLOBAL_LOG_LEVEL");
  runtime_stub.GetSlogStub().SetLevelInfo();
  GE_MAKE_GUARD(restore_log_level, []() { dlog_setlevel(0, 3, 0); });

  GuardCodegen codegen;
  auto ge_graph = std::unique_ptr<Graph>(static_cast<Graph *>(static_cast<void *>(EsBuildGraphAndReset(graph_))));
  auto compute_graph = GraphUtilsEx::GetComputeGraph(*ge_graph);
  auto attr = compute_graph->GetOrCreateAttrsGroup<ShapeEnvAttr>();
  ASSERT_NE(attr, nullptr);
  ShapeEnvGuarder guard(attr);
  const auto s0 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(0, 0));
  const auto s1 = attr->CreateSymbol(3, MakeShared<InputShapeSource>(1, 0));
  EXPECT_SYMBOL_EQ(s0, s1);
  ASSERT_EQ(codegen.GuardFuncCodegenAndCompile(compute_graph), ge::GRAPH_SUCCESS);

  std::vector<gert::Tensor> hit_inputs;
  hit_inputs.emplace_back(make_tensor({3}));
  hit_inputs.emplace_back(make_tensor({3}));
  auto *gep0 = guardCheckCache_->FindOrCreateGuarded(hit_inputs);
  ASSERT_NE(gep0, nullptr);
  ASSERT_TRUE(gep0->SetCompiled(7U, compute_graph));

  std::vector<gert::Tensor> miss_inputs;
  miss_inputs.emplace_back(make_tensor({3}));
  miss_inputs.emplace_back(make_tensor({5}));
  std::string miss_reasons;
  EXPECT_EQ(guardCheckCache_->FindGuardedExecutionPoint(miss_inputs, &miss_reasons), nullptr);
  EXPECT_NE(miss_reasons.find("GEP(7):"), std::string::npos);
  EXPECT_NE(miss_reasons.find("ExpectEq(s0, s1)"), std::string::npos);

  runtime_stub.GetSlogStub().Clear();
  auto *gep1 = guardCheckCache_->FindOrCreateGuarded(miss_inputs);
  ASSERT_NE(gep1, nullptr);
  bool found_event_log = false;
  for (const auto &log : runtime_stub.GetSlogStub().GetLogs(DLOG_INFO)) {
    if (log.content.find("[GuardMiss]") != std::string::npos &&
        log.content.find("in0:[3], in1:[5]") != std::string::npos &&
        log.content.find("ExpectEq(s0, s1)") != std::string::npos) {
      found_event_log = true;
      break;
    }
  }
  EXPECT_TRUE(found_event_log);
}

TEST_F(GuardCacheUT, GuardGen_EvictsLowestPriorityNotHotTailAndKeepsDescendingOrder) {
  // slow_test_limit = 4000，包含 3 次 Guard SO g++ 编译。
  graph1_ = EsCreateGraphBuilder("Hello1");
  graph2_ = EsCreateGraphBuilder("Hello2");
  graph3_ = EsCreateGraphBuilder("Hello3");
  GE_MAKE_GUARD(destroy_builders, [this]() {
    EsDestroyGraphBuilder(graph1_);
    EsDestroyGraphBuilder(graph2_);
    EsDestroyGraphBuilder(graph3_);
    graph1_ = nullptr;
    graph2_ = nullptr;
    graph3_ = nullptr;
  });
  auto graph1 = make_computer_graph1();
  auto graph2 = make_computer_graph2();
  auto graph3 = make_computer_graph3();

  std::vector<gert::Tensor> in1;
  in1.emplace_back(make_tensor({3, 4}));
  in1.emplace_back(make_tensor({2, 4}));
  std::vector<gert::Tensor> in2;
  in2.emplace_back(make_tensor({2, 4}));
  in2.emplace_back(make_tensor({2, 4}));
  std::vector<gert::Tensor> in3;
  in3.emplace_back(make_tensor({1, 4}));
  in3.emplace_back(make_tensor({2, 4}));

  auto *gep1 = guardCheckCache_->FindOrCreateGuarded(in1);
  ASSERT_NE(gep1, nullptr);
  ASSERT_TRUE(gep1->SetCompiled(1U, graph1));
  // Hit gep1 once so its priority is 1.
  EXPECT_EQ(guardCheckCache_->FindGuardedExecutionPoint(in1), gep1);
  EXPECT_EQ(gep1->GetPriority(), 1U);

  auto *gep2 = guardCheckCache_->FindOrCreateGuarded(in2);
  ASSERT_NE(gep2, nullptr);
  ASSERT_TRUE(gep2->SetCompiled(2U, graph2));
  // gep2 is inserted at tail with priority 0; hit it 5 times so it becomes hotter than gep1.
  for (size_t i = 0U; i < 5U; ++i) {
    EXPECT_EQ(guardCheckCache_->FindGuardedExecutionPoint(in2), gep2);
  }
  EXPECT_EQ(gep2->GetPriority(), 5U);

  // Inserting gep3 must evict gep1 (priority 1), preserving hot tail gep2 (priority 5).
  auto *gep3 = guardCheckCache_->FindOrCreateGuarded(in3);
  ASSERT_NE(gep3, nullptr);
  ASSERT_TRUE(gep3->SetCompiled(3U, graph3));
  EXPECT_EQ(guardCheckCache_->GetSavedCacheNum(), 2U);
  EXPECT_EQ(guardCheckCache_->FindGuardedExecutionPoint(in2), gep2);
  EXPECT_EQ(guardCheckCache_->FindGuardedExecutionPoint(in3), gep3);
  EXPECT_EQ(guardCheckCache_->FindGuardedExecutionPoint(in1), nullptr);
}
}  // namespace ge
