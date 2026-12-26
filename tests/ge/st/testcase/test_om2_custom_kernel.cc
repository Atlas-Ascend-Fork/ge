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
#include <dlfcn.h>
#include <memory>
#include <string>
#include <utility>
#include <vector>
#include "../../common/om2_generated_model_runner.h"
#include "../../common/om2_dynamic_host_graph.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/critical_section_config.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/kernel_tags.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "framework/common/helper/om2_package_helper.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "register/kernel_registry.h"
#include "stub/gert_runtime_stub.h"
#include "../../ut/ge/graph/load/om2_package_test_utils.h"

namespace gert {
namespace {
using Om2CustomKernelST = ge::om2_test::DynamicPackageTest;

void SetRegistration(ge::FastNode &node, const char *run, const char *creator) {
  auto *desc = node.GetOpDescBarePtr();
  ASSERT_TRUE(ge::AttrUtils::SetStr(desc, attr::kCustomKernelSoPath, OM2_CUSTOM_TEST_PLUGIN));
  ASSERT_TRUE(ge::AttrUtils::SetStr(desc, attr::kCustomRunFuncSymbol, run));
  if (creator != nullptr) {
    ASSERT_TRUE(ge::AttrUtils::SetStr(desc, attr::kCustomOutputsCreatorSymbol, creator));
  }
}

void SetCategory(ge::FastNode &node, const char *category) {
  ASSERT_TRUE(ge::AttrUtils::SetStr(node.GetOpDescBarePtr(), attr::kCustomKernelCategory, category));
}

void BuildBufferGraph(ge::ExecuteGraph &graph, const char *name, const char *run, const char *creator,
                      ge::ModelBufferData &data, ge::ModelBufferData &empty) {
  const ge::GeTensorDesc port(ge::GeShape({1}), ge::FORMAT_ND, ge::DT_INT64);
  auto *read = om2_test::AddNode(graph, name, "Om2CustomBufferST", {port, port}, {port});
  auto *write = om2_test::AddNode(graph, "write", "Om2CustomWriteChecksumST", {port, port}, {});
  auto *output = om2_test::AddNode(graph, "output", "OutputData", {}, {port});
  ASSERT_NE(read, nullptr);
  ASSERT_NE(write, nullptr);
  ASSERT_NE(output, nullptr);
  ASSERT_NO_FATAL_FAILURE(SetRegistration(*read, run, creator));
  ASSERT_NO_FATAL_FAILURE(SetRegistration(*write, "WriteChecksum", nullptr));
  int32_t index = 0;
  for (auto *buffer : {&data, &empty}) {
    auto *constant = om2_test::AddNode(graph, index == 0 ? "bytes" : "empty", "Const", {}, {port});
    ASSERT_NE(constant, nullptr);
    ASSERT_TRUE(ge::AttrUtils::SetZeroCopyBytes(
        constant->GetOpDescBarePtr(), kConstValue,
        ge::Buffer::CopyFrom(reinterpret_cast<const uint8_t *>(&buffer), sizeof(buffer))));
    ASSERT_NE(graph.AddEdge(constant, 0, read, index++), nullptr);
  }
  ASSERT_NE(graph.AddEdge(read, 0, write, 0), nullptr);
  ASSERT_NE(graph.AddEdge(output, 0, write, 1), nullptr);
  ASSERT_TRUE(ge::AttrUtils::SetListTensor(graph, attr::kModelInputs, std::vector<ge::GeTensor>{}));
  ge::GeTensor output_tensor(port);
  output_tensor.MutableTensorDesc().SetName("checksum");
  ASSERT_TRUE(ge::AttrUtils::SetListTensor(graph, attr::kModelOutputs, {output_tensor}));
  ASSERT_EQ(ge::ExecuteGraphUtils::SetGraphOutputs(&graph, {{output, 0}}), ge::GRAPH_SUCCESS);
}

// 自定义 kernel 在收集执行计划时注册，早于常量收集。用非法的模型缓冲区让构建停在常量收集阶段，
// 这样不编译生成的代码就可以检查注册表。缓冲区的地址被写进常量节点，必须存活到构建结束，
// 所以和图一起在这个函数内创建。
void BuildGraphStoppedAfterKernelRegistration(const std::string &name, const char *category,
                                              const char *run = "ReadBuffer") {
  ge::ModelBufferData invalid{};
  invalid.length = 3U;
  ge::ModelBufferData empty{};
  auto graph = std::make_shared<ge::ExecuteGraph>("custom_category");
  ASSERT_NO_FATAL_FAILURE(BuildBufferGraph(*graph, name.c_str(), run, "CreateChecksum", invalid, empty));
  if (category != nullptr) {
    auto *read = ge::ExecuteGraphUtils::FindNodeFromAllNodes(graph.get(), name.c_str());
    ASSERT_NE(read, nullptr);
    ASSERT_NO_FATAL_FAILURE(SetCategory(*read, category));
  }
  auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  GertModelData model;
  EXPECT_NE(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
  EXPECT_TRUE(model.models.empty());
}

// 测试插件按类别记录 kernel 实际执行时所在的线程，并导出读取记录的函数。这里与 GE 用同一个路径打开插件，
// 取到的是同一个插件对象。
struct ThreadRecord {
  void *plugin = dlopen(OM2_CUSTOM_TEST_PLUGIN, RTLD_NOW | RTLD_LOCAL);
  unsigned long (*first_thread)(int) = plugin == nullptr
                                           ? nullptr
                                           : reinterpret_cast<unsigned long (*)(int)>(dlsym(plugin, "GetFirstThread"));
  int (*thread_changed)(int) = plugin == nullptr ? nullptr
                                                 : reinterpret_cast<int (*)(int)>(dlsym(plugin, "GetThreadChanged"));
  void (*reset)() = plugin == nullptr ? nullptr : reinterpret_cast<void (*)()>(dlsym(plugin, "ResetThreadRecord"));

  ~ThreadRecord() {
    if (plugin != nullptr) {
      (void)dlclose(plugin);
    }
  }
};

// 每一类 kernel 实际执行时所在的线程，下标依次是 launch 类、memory 类、其余类别。
struct ThreadAssignment {
  unsigned long thread[3] = {};
  bool changed = false;  // 同一类的 kernel 是否出现在不同线程上
};

// 依次处理模型输入的自定义 kernel，输入和输出各是一个 int64。
struct ChainKernel {
  const char *name;
  const char *run;
  const char *category;  // 空指针表示不声明类别
};

// 模型输入依次经过 chain 中的自定义 kernel 后写入模型输出，输出值等于输入值。
// 同类型的节点用不同的节点名注册各自的执行函数和线程类别。
void BuildThreadGraph(ge::ExecuteGraph &graph, const std::vector<ChainKernel> &chain, const char *suffix) {
  const ge::GeTensorDesc port(ge::GeShape({1}), ge::FORMAT_ND, ge::DT_INT64);
  auto *input = om2_test::AddNode(graph, "input", "Data", {}, {port});
  auto *write = om2_test::AddNode(graph, "Om2CustomChainWriteST", "Om2CustomChainST", {port, port}, {});
  auto *output = om2_test::AddNode(graph, "output", "OutputData", {}, {port});
  ASSERT_NE(input, nullptr);
  ASSERT_NE(write, nullptr);
  ASSERT_NE(output, nullptr);
  ASSERT_TRUE(ge::AttrUtils::SetInt(input->GetOpDescBarePtr(), attr::kIndex, 0));
  ASSERT_NO_FATAL_FAILURE(SetRegistration(*write, "WriteChecksum", nullptr));
  auto *producer = input;
  for (const auto &item : chain) {
    const std::string name = std::string(item.name) + suffix;
    auto *node = om2_test::AddNode(graph, name.c_str(), "Om2CustomChainST", {port}, {port});
    ASSERT_NE(node, nullptr);
    ASSERT_NO_FATAL_FAILURE(SetRegistration(*node, item.run, "CreateChecksum"));
    if (item.category != nullptr) {
      ASSERT_NO_FATAL_FAILURE(SetCategory(*node, item.category));
    }
    ASSERT_NE(graph.AddEdge(producer, 0, node, 0), nullptr);
    producer = node;
  }
  ASSERT_NE(graph.AddEdge(producer, 0, write, 0), nullptr);
  ASSERT_NE(graph.AddEdge(output, 0, write, 1), nullptr);
  ge::GeTensor input_tensor(port);
  input_tensor.MutableTensorDesc().SetName("input");
  ge::GeTensor output_tensor(port);
  output_tensor.MutableTensorDesc().SetName("output");
  ASSERT_TRUE(ge::AttrUtils::SetListTensor(graph, attr::kModelInputs, {input_tensor}));
  ASSERT_TRUE(ge::AttrUtils::SetListTensor(graph, attr::kModelOutputs, {output_tensor}));
  ASSERT_EQ(ge::ExecuteGraphUtils::SetGraphOutputs(&graph, {{output, 0}}), ge::GRAPH_SUCCESS);
}

// 以 MAX_RUNTIME_CORE_NUMBER 等于 thread_count 生成模型并运行一次，记录每一类 kernel 实际所在的线程。
// 图中的 kernel 名带有 suffix。
void RunAndRecordThreads(const ThreadRecord &record, const char *thread_count, const std::vector<ChainKernel> &chain,
                         const char *suffix, ThreadAssignment &assignment) {
  ge::om2_test::ScopedEnvVar workers("MAX_RUNTIME_CORE_NUMBER", thread_count);
  GertModelData model;
  {
    auto graph = std::make_shared<ge::ExecuteGraph>("custom_kernel_threads");
    ASSERT_NO_FATAL_FAILURE(BuildThreadGraph(*graph, chain, suffix));
    auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
    ASSERT_NE(facade, nullptr);
    ASSERT_EQ(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
  }
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(*model.models[0]->runtime)) << runner.Error();
  ASSERT_EQ(runner.Load(GertModelLoadConfig{}), ACL_SUCCESS);
  record.reset();
  int64_t value = 779;
  Tensor input({{1}, {1}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnHost, ge::DT_INT64, &value);
  input.SetSize(sizeof(value));
  int64_t result = -1;
  Tensor output({{1}, {1}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnHost, ge::DT_INT64, &result);
  output.SetSize(sizeof(result));
  Tensor *inputs[] = {&input};
  Tensor *outputs[] = {&output};
  GertModelRunConfig config;
  config.input_count = 1U;
  config.input_data = inputs;
  config.output_count = 1U;
  config.output_data = outputs;
  ASSERT_EQ(runner.Run(config), ACL_SUCCESS);
  EXPECT_EQ(result, value);
  ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  assignment = {};
  for (size_t group = 0U; group < 3U; ++group) {
    assignment.thread[group] = record.first_thread(static_cast<int>(group));
    assignment.changed = assignment.changed || (record.thread_changed(static_cast<int>(group)) != 0);
  }
}

void CheckRegisteredCreator() {
  const auto *funcs = KernelRegistry::GetInstance().FindKernelFuncs("Om2CustomReadBufferST");
  ASSERT_NE(funcs, nullptr);
  ASSERT_NE(funcs->outputs_creator, nullptr);
  EXPECT_NE(funcs->outputs_creator(nullptr, nullptr), ge::GRAPH_SUCCESS);
  KernelContext context{};
  EXPECT_NE(funcs->outputs_creator(nullptr, &context), ge::GRAPH_SUCCESS);
  ge::ExecuteGraph creator_graph("creator_node");
  auto *read = om2_test::AddNode(creator_graph, "Om2CustomReadBufferST", "Om2CustomBufferST", {}, {});
  ASSERT_NE(read, nullptr);
  Chain chain{};
  auto *run_context = context.GetContext();
  run_context->input_size = 0U;
  run_context->output_size = 1U;
  run_context->output_start = run_context->values;
  run_context->values[0] = reinterpret_cast<AsyncAnyValue *>(&chain);
  EXPECT_EQ(funcs->outputs_creator(read, &context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(chain.GetValue<int64_t>(), 11);
  auto *unknown = om2_test::AddNode(creator_graph, "unknown", "Om2CustomReadBufferST", {}, {});
  ASSERT_NE(unknown, nullptr);
  EXPECT_NE(funcs->outputs_creator(unknown, &context), ge::GRAPH_SUCCESS);
  EXPECT_EQ(KernelRegistry::GetInstance().FindKernelFuncs("Om2CustomBufferST"), nullptr);
}

TEST_F(Om2CustomKernelST, RunsDynamicallyRegisteredKernelsWithRestoredModelBuffers) {
  // slow_test_limit = 3000
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  GertModelData model;
  {
    ge::ModelBufferData data;
    data.data.reset(new uint8_t[3U]{3U, 0U, 255U}, std::default_delete<uint8_t[]>());
    data.length = 3U;
    ge::ModelBufferData empty{};
    auto graph = std::make_shared<ge::ExecuteGraph>("custom_buffer");
    ASSERT_NO_FATAL_FAILURE(
        BuildBufferGraph(*graph, "Om2CustomReadBufferST", "ReadBuffer", "CreateChecksum", data, empty));
    // 模拟仍携带旧属性的 FXRT 节点。图中的另一个自定义节点只携带加载所需的属性。
    auto *const read = ge::ExecuteGraphUtils::FindNodeFromAllNodes(graph.get(), "Om2CustomReadBufferST");
    ASSERT_NE(read, nullptr);
    ASSERT_TRUE(ge::AttrUtils::SetStr(read->GetOpDescBarePtr(), "_custom_kernel_name", read->GetTypePtr()));
    auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
    ASSERT_NE(facade, nullptr);
    ASSERT_EQ(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
    ASSERT_NO_FATAL_FAILURE(CheckRegisteredCreator());
  }

  ASSERT_EQ(model.models.size(), 1U);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(*model.models[0]->runtime)) << runner.Error();
  for (int i = 0; i < 2; ++i) {
    ASSERT_EQ(runner.Load(GertModelLoadConfig{}), ACL_SUCCESS);
    int64_t checksum = -1;
    Tensor tensor({{1}, {1}}, {ge::FORMAT_ND, ge::FORMAT_ND, {}}, kOnHost, ge::DT_INT64, &checksum);
    tensor.SetSize(sizeof(checksum));
    Tensor *outputs[] = {&tensor};
    GertModelRunConfig config;
    config.output_count = 1U;
    config.output_data = outputs;
    ASSERT_EQ(runner.Run(config), ACL_SUCCESS);
    EXPECT_EQ(checksum, 11 + 3 + 3 * 255);
    ASSERT_EQ(runner.Unload(), ACL_SUCCESS);
  }
}

TEST_F(Om2CustomKernelST, RejectsUnavailableSymbolsBeforePublishingModel) {
  struct Symbols {
    const char *run;
    const char *creator;
    const char *diagnostic;
  };
  for (const Symbols &symbols :
       {Symbols{"MissingRun", nullptr, "Failed to resolve custom RunFunc MissingRun"},
        Symbols{"ReadBuffer", "MissingCreator", "Failed to resolve custom OutputsCreator MissingCreator"}}) {
    SCOPED_TRACE(symbols.diagnostic);
    GertRuntimeStub stub;
    ge::ModelBufferData empty{};
    auto graph = std::make_shared<ge::ExecuteGraph>("invalid_custom");
    ASSERT_NO_FATAL_FAILURE(
        BuildBufferGraph(*graph, "Om2InvalidCustomSymbolsST", symbols.run, symbols.creator, empty, empty));
    auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
    ASSERT_NE(facade, nullptr);
    GertModelData model;
    EXPECT_NE(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
    EXPECT_TRUE(model.models.empty());
    EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, symbols.diagnostic), -1);
  }
}

TEST_F(Om2CustomKernelST, RejectsMalformedRegistrationBeforePublishingModel) {
  struct Case {
    const char *key;
    const char *replacement;
    const char *diagnostic;
  };
  const Case cases[] = {
      {attr::kCustomKernelSoPath, nullptr, "missing its shared library path"},
      {attr::kCustomKernelSoPath, "", "missing its shared library path"},
      {attr::kCustomRunFuncSymbol, nullptr, "missing its RunFunc symbol"},
      {attr::kCustomRunFuncSymbol, "", "missing its RunFunc symbol"},
      {attr::kCustomKernelSoPath, "/nonexistent/libom2_test_custom.so", "Failed to load custom kernel library"},
  };
  for (const auto &item : cases) {
    SCOPED_TRACE(item.diagnostic);
    GertRuntimeStub stub;
    ge::ModelBufferData empty{};
    auto graph = std::make_shared<ge::ExecuteGraph>("invalid_custom_metadata");
    constexpr char name[] = "Om2InvalidRegistrationST";
    ASSERT_NO_FATAL_FAILURE(BuildBufferGraph(*graph, name, "ReadBuffer", "CreateChecksum", empty, empty));
    auto *read = ge::ExecuteGraphUtils::FindNodeFromAllNodes(graph.get(), name);
    ASSERT_NE(read, nullptr);
    auto *desc = read->GetOpDescBarePtr();
    if (item.replacement == nullptr) {
      ASSERT_EQ(desc->DelAttr(item.key), ge::GRAPH_SUCCESS);
    } else {
      ASSERT_TRUE(ge::AttrUtils::SetStr(desc, item.key, item.replacement));
    }
    auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
    ASSERT_NE(facade, nullptr);
    GertModelData model;
    EXPECT_NE(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
    EXPECT_TRUE(model.models.empty());
    EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, item.diagnostic), -1);
  }
}

TEST_F(Om2CustomKernelST, RejectsInvalidModelBufferHandlesAndPayloads) {
  for (const bool null_handle : {true, false}) {
    SCOPED_TRACE(null_handle);
    GertRuntimeStub stub;
    ge::ModelBufferData source{};
    source.length = 3U;
    ge::ModelBufferData empty{};
    auto graph = std::make_shared<ge::ExecuteGraph>("invalid_custom_buffer");
    ASSERT_NO_FATAL_FAILURE(
        BuildBufferGraph(*graph, "Om2InvalidModelBufferST", "ReadBuffer", "CreateChecksum", source, empty));
    if (null_handle) {
      auto *node = ge::ExecuteGraphUtils::FindNodeFromAllNodes(graph.get(), "bytes");
      ASSERT_NE(node, nullptr);
      ge::ModelBufferData *missing = nullptr;
      ASSERT_TRUE(ge::AttrUtils::SetZeroCopyBytes(
          node->GetOpDescBarePtr(), kConstValue,
          ge::Buffer::CopyFrom(reinterpret_cast<const uint8_t *>(&missing), sizeof(missing))));
    }
    auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
    ASSERT_NE(facade, nullptr);
    GertModelData model;
    EXPECT_NE(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
    EXPECT_TRUE(model.models.empty());
    EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR,
                                         null_handle ? "has invalid buffer metadata" : "has a null buffer with size 3"),
              -1);
  }
}

TEST_F(Om2CustomKernelST, MissingRuntimeKernelFailsLoadAfterDefaultCollection) {
  // slow_test_limit = 4000
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  GertRuntimeStub stub;
  auto graph = om2_test::AffineGraph(false);
  ASSERT_NE(graph, nullptr);
  constexpr char type[] = "Om2MissingRunFuncST";
  ASSERT_EQ(KernelRegistry::GetInstance().FindKernelFuncs(type), nullptr);
  ASSERT_NE(om2_test::AddNode(*graph, "unknown", type, {}, {}), nullptr);
  auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  GertModelData model;
  ASSERT_EQ(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
  ASSERT_EQ(model.models.size(), 1U);
  ge::om2_test::GeneratedModelRunner runner;
  ASSERT_TRUE(runner.Open(*model.models[0]->runtime)) << runner.Error();
  EXPECT_NE(runner.Load(GertModelLoadConfig{}), ACL_SUCCESS);
}

TEST_F(Om2CustomKernelST, RejectsDifferentSymbolsForTheSameNodeName) {
  GertRuntimeStub stub;
  constexpr char name[] = "Om2ConflictingCustomST";
  ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration(name, nullptr));
  ASSERT_NE(KernelRegistry::GetInstance().FindKernelFuncs(name), nullptr);
  ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration(name, nullptr, "WriteChecksum"));
  EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, "Conflicting custom registration metadata"), -1);
}

/**
 * 用例描述
 *   同名原生注册项与自定义节点的执行函数和线程归属相同，但原生注册项缺少输出创建函数。
 * 预置条件
 *   注册插件中的 ReadBuffer，不设置输出创建函数。
 * 测试步骤
 *   构建包含同名节点的校验和模型，节点声明执行函数 ReadBuffer 和输出创建函数 CreateChecksum。
 * 预期结果
 *   构建时报告输出创建函数冲突，未生成模型，原生注册项保持不变。
 */
TEST_F(Om2CustomKernelST, RejectsNativeRegistrationMissingDeclaredOutputsCreator) {
  const std::unique_ptr<void, int (*)(void *)> plugin(dlopen(OM2_CUSTOM_TEST_PLUGIN, RTLD_NOW | RTLD_LOCAL), dlclose);
  ASSERT_NE(plugin, nullptr);
  KernelRegistry::KernelFuncs funcs{};
  funcs.run_func = reinterpret_cast<KernelRegistry::KernelFunc>(dlsym(plugin.get(), "ReadBuffer"));
  ASSERT_NE(funcs.run_func, nullptr);
  GertRuntimeStub stub;
  const std::string name = "Om2NativeReadWithoutCreatorST";
  stub.GetKernelStub().SetUp(name, funcs);

  ge::ModelBufferData data{};
  data.data.reset(new uint8_t[3U]{3U, 0U, 255U}, std::default_delete<uint8_t[]>());
  data.length = 3U;
  ge::ModelBufferData empty{};
  auto graph = std::make_shared<ge::ExecuteGraph>("custom_creator_conflict");
  ASSERT_NO_FATAL_FAILURE(BuildBufferGraph(*graph, name.c_str(), "ReadBuffer", "CreateChecksum", data, empty));
  auto facade = ge::GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  GertModelData model;
  EXPECT_NE(ge::Om2PackageHelper().BuildGertModelDataFromGraph(*facade, model), ge::SUCCESS);
  EXPECT_TRUE(model.models.empty());
  EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, ("Conflicting OutputsCreator for kernel " + name).c_str()), -1);
  const auto *info = KernelRegistry::GetInstance().FindKernelInfo(name);
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->func.run_func, funcs.run_func);
  EXPECT_EQ(info->func.outputs_creator, nullptr);
  EXPECT_TRUE(info->critical_section.empty());
}

/**
 * 用例描述：自定义 kernel 节点上各种合法的类别声明换算出的并发声明值、划分到的线程和换算结果日志
 * 预置条件：
 *   1. 测试插件导出 ReadBuffer 和 CreateChecksum，自定义 kernel 通过节点属性登记
 *   2. 日志打桩的级别设为 INFO
 * 测试步骤：
 *   1. 对下表中的每一种类别声明，构造一个自定义 kernel 节点带该声明的图
 *   2. 生成模型，用非法的模型缓冲区让生成过程停在常量收集阶段
 *   3. 检查注册表中的并发声明值、线程数为 3 时 ClassifyKernelTask 返回的线程和换算结果日志
 * 预期结果：
 *   1. 并发声明值和线程与下表一致：launch 对应 LAUNCH 线程，memory 对应 MEMORY 线程，tiling、infer_shape
 *      和未声明类别对应 NORMAL 线程
 *   2. 声明多个类别时取线程优先级最高的类别；类别的先后顺序、重复的类别、空的片段和类别两侧的空白不影响结果
 *   3. 每种声明都有一条换算结果日志，日志给出 kernel 名、声明的原始字符串和选出的类别，没有警告
 */
TEST_F(Om2CustomKernelST, ConvertsDeclaredCategoriesToCriticalSections) {
  GertRuntimeStub stub;
  stub.GetSlogStub().SetLevelInfo();
  struct Case {
    const char *category;  // 空指针表示不设置类别属性
    const char *critical_section;
    ExecTaskType thread;
    const char *selected;
  };
  const Case cases[] = {
      {"launch", kKernelLaunch.c_str(), ExecTaskType::LAUNCH, "launch"},
      {"memory", kKernelUseMemory.c_str(), ExecTaskType::MEMORY, "memory"},
      {"tiling", "", ExecTaskType::NORMAL, "tiling"},
      {"infer_shape", "", ExecTaskType::NORMAL, "infer_shape"},
      {"infer_shape,tiling", "", ExecTaskType::NORMAL, "tiling"},
      {nullptr, "", ExecTaskType::NORMAL, "none"},
      {"", "", ExecTaskType::NORMAL, "none"},
      {"launch,memory", kKernelLaunch.c_str(), ExecTaskType::LAUNCH, "launch"},
      {"memory,launch", kKernelLaunch.c_str(), ExecTaskType::LAUNCH, "launch"},
      {"memory,tiling", kKernelUseMemory.c_str(), ExecTaskType::MEMORY, "memory"},
      {"memory,infer_shape", kKernelUseMemory.c_str(), ExecTaskType::MEMORY, "memory"},
      {"launch,,launch,", kKernelLaunch.c_str(), ExecTaskType::LAUNCH, "launch"},
      {" memory , tiling ", kKernelUseMemory.c_str(), ExecTaskType::MEMORY, "memory"},
      {"tiling,tiling", "", ExecTaskType::NORMAL, "tiling"},
      {",,", "", ExecTaskType::NORMAL, "none"},
  };
  // 已加载的自定义 kernel 在进程内缓存，换算结果日志只在首次加载时打印。
  // 每轮执行使用不同的 kernel 名，日志断言在重复执行时仍然成立。
  static size_t round = 0U;
  const std::string prefix = "Om2CustomCategory" + std::to_string(round++) + "_";
  size_t index = 0U;
  for (const auto &item : cases) {
    const std::string name = prefix + std::to_string(index++) + "ST";
    SCOPED_TRACE(name);
    ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration(name, item.category));
    const auto *info = KernelRegistry::GetInstance().FindKernelInfo(name);
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->critical_section, item.critical_section);
    EXPECT_EQ(ClassifyKernelTask(name.c_str(), 3U), item.thread);
    const std::string declared = item.category == nullptr ? "" : item.category;
    const std::string conversion_log =
        "Custom kernel " + name + " declares [" + declared + "], selected category is " + item.selected + ".";
    EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_INFO, conversion_log.c_str()), -1);
    EXPECT_EQ(stub.GetSlogStub().FindLog(DLOG_WARN, ("Custom kernel " + name + " has unknown category").c_str()), -1);
  }
}

/**
 * 用例描述：自定义 kernel 的类别声明中含有不能识别的类别时的处理
 * 预置条件：
 *   1. 测试插件导出 ReadBuffer 和 CreateChecksum，自定义 kernel 通过节点属性登记
 *   2. 日志打桩的级别设为 WARNING
 * 测试步骤：
 *   1. 对下表中的每一种类别声明，构造一个自定义 kernel 节点带该声明的图
 *   2. 生成模型，用非法的模型缓冲区让生成过程停在常量收集阶段
 *   3. 检查注册表中的并发声明值和警告日志
 * 预期结果：
 *   1. 每个不能识别的类别产生一条警告，警告给出 kernel 名和这个类别名
 *   2. 不能识别的类别被忽略，其余类别仍然有效：launchh,memory 和 memory,launchh 的并发声明值都是 memory
 *   3. 所有类别都不能识别时，并发声明值为空串
 */
TEST_F(Om2CustomKernelST, IgnoresUnknownCategoriesWithWarning) {
  GertRuntimeStub stub;
  stub.GetSlogStub().SetLevel(DLOG_WARN);
  struct Case {
    const char *category;
    const char *critical_section;
    std::vector<const char *> unknown;
  };
  const Case cases[] = {
      {"launchh,memory", kKernelUseMemory.c_str(), {"launchh"}},
      {"memory,launchh", kKernelUseMemory.c_str(), {"launchh"}},
      {"launchh", "", {"launchh"}},
      {"tilng,infershape", "", {"tilng", "infershape"}},
  };
  // 警告只在自定义 kernel 首次加载时打印，每轮执行使用不同的 kernel 名。
  static size_t round = 0U;
  const std::string prefix = "Om2CustomUnknownCategory" + std::to_string(round++) + "_";
  size_t index = 0U;
  for (const auto &item : cases) {
    const std::string name = prefix + std::to_string(index++) + "ST";
    SCOPED_TRACE(name);
    ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration(name, item.category));
    const auto *info = KernelRegistry::GetInstance().FindKernelInfo(name);
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->critical_section, item.critical_section);
    for (const auto *unknown : item.unknown) {
      EXPECT_NE(stub.GetSlogStub().FindLog(
                    DLOG_WARN, ("Custom kernel " + name + " has unknown category " + unknown + ",").c_str()),
                -1);
    }
  }
}

/**
 * 用例描述：同一个 kernel 名的节点上类别声明的字符串不同时，模型生成失败
 * 预置条件：
 *   1. 测试插件导出 ReadBuffer 和 CreateChecksum，自定义 kernel 通过节点属性登记
 *   2. 两个图中使用相同的节点名，类别声明分别为 first 和 second
 * 测试步骤：
 *   1. 对下表中的每一组类别声明，构造上述的图
 *   2. 生成模型
 * 预期结果：
 *   1. 模型生成失败，错误日志给出 Conflicting custom registration metadata 和 kernel 名
 *   2. 类别字符串按原样比较，launch 与两侧带空白的 launch 也视为不同的声明
 */
TEST_F(Om2CustomKernelST, RejectsDifferentCategoriesForTheSameNodeName) {
  GertRuntimeStub stub;
  const std::pair<const char *, const char *> cases[] = {{"launch", "memory"}, {"launch", " launch "}};
  size_t index = 0U;
  for (const auto &item : cases) {
    const std::string name = "Om2CustomConflictingCategory" + std::to_string(index++) + "ST";
    SCOPED_TRACE(name);
    ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration(name, item.first));
    ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration(name, item.second));
    EXPECT_NE(
        stub.GetSlogStub().FindLog(DLOG_ERROR, ("Conflicting custom registration metadata for kernel " + name).c_str()),
        -1);
  }
}

/**
 * 用例描述：同一个 kernel 名的节点上，没有类别属性与类别属性为空字符串不视为冲突
 * 预置条件：
 *   1. 测试插件导出 ReadBuffer 和 CreateChecksum，自定义 kernel 通过节点属性登记
 *   2. 两个图中使用相同的节点名，第一个图没有类别属性，第二个图的类别属性为空字符串
 * 测试步骤：
 *   1. 构造上述的图并生成模型，生成过程停在常量收集阶段
 *   2. 检查错误日志和注册表
 * 预期结果：
 *   1. 没有 Conflicting custom registration metadata 错误日志
 *   2. 注册表中有这个 kernel，并发声明值为空串
 */
TEST_F(Om2CustomKernelST, AcceptsMissingAndEmptyCategoryForTheSameNodeName) {
  GertRuntimeStub stub;
  ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration("Om2CustomSharedCategoryST", nullptr));
  ASSERT_NO_FATAL_FAILURE(BuildGraphStoppedAfterKernelRegistration("Om2CustomSharedCategoryST", ""));
  EXPECT_EQ(stub.GetSlogStub().FindLog(DLOG_ERROR, "Conflicting custom registration metadata"), -1);
  const auto *info = KernelRegistry::GetInstance().FindKernelInfo("Om2CustomSharedCategoryST");
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->critical_section, "");
}

/**
 * 用例描述：同类型的自定义 kernel 按节点名查找各自的执行函数和输出创建函数，并在声明的线程上执行
 * 预置条件：
 *   1. 测试插件导出记录执行线程的 kernel，每个 kernel 把输入的 int64 原样写到输出
 *   2. 模型输入依次经过一个读取输入的 kernel、两个 launch 类 kernel、两个 memory 类 kernel、一个 tiling 类
 *      kernel 和一个未声明类别的 kernel，结果写入模型输出
 * 测试步骤：
 *   1. 把 MAX_RUNTIME_CORE_NUMBER 设为 1，生成、加载并运行模型，读取插件记录的线程
 *   2. 把 MAX_RUNTIME_CORE_NUMBER 设为 3，更换处理输入的节点名后重复上一步
 * 预期结果：
 *   1. 线程数为 1 时，三类 kernel 都在同一条线程上执行
 *   2. 线程数为 3 时，launch 类、memory 类和其余类别分别在三条不同的线程上执行，同一类的 kernel 在同一条线程上执行
 *   3. 两种线程数下模型输出都与输入相同
 */
TEST_F(Om2CustomKernelST, RunsKernelsOnTheThreadOfTheirDeclaredCategory) {
  // slow_test_limit = 5000
  // 分别以线程数 1 和 3 各生成并运行一次模型，两次都包含生成的模型代码的编译。
  ge::GetThreadLocalContext().SetGraphOption(
      {{"ge.buildConfig", "make -s CXXFLAGS='-std=c++17 -fPIC -O0 -D_GLIBCXX_USE_CXX11_ABI=0'"}});
  // 第一个 kernel 读取模型输入，后面的 kernel 因此都在每次运行时执行，不会被移到加载阶段。
  const std::vector<ChainKernel> chain = {
      {"Om2CustomThreadInputST", "ReadInput", nullptr},       {"Om2CustomThreadLaunch0ST", "LaunchThread", "launch"},
      {"Om2CustomThreadLaunch1ST", "LaunchThread", "launch"}, {"Om2CustomThreadMemory0ST", "MemoryThread", "memory"},
      {"Om2CustomThreadMemory1ST", "MemoryThread", "memory"}, {"Om2CustomThreadTilingST", "NormalThread", "tiling"},
      {"Om2CustomThreadNoneST", "NormalThread", nullptr},
  };
  ThreadRecord record;
  ASSERT_NE(record.plugin, nullptr);
  ASSERT_NE(record.first_thread, nullptr);
  ASSERT_NE(record.thread_changed, nullptr);
  ASSERT_NE(record.reset, nullptr);
  for (const int invalid_group : {-1, 3}) {
    EXPECT_EQ(record.first_thread(invalid_group), 0UL);
    EXPECT_EQ(record.thread_changed(invalid_group), -1);
  }

  // 线程数为 1 时所有 kernel 在同一条线程上执行。
  ThreadAssignment serial;
  ASSERT_NO_FATAL_FAILURE(RunAndRecordThreads(record, "1", chain, "Serial", serial));
  ASSERT_NE(serial.thread[0], 0UL);
  EXPECT_EQ(serial.thread[1], serial.thread[0]);
  EXPECT_EQ(serial.thread[2], serial.thread[0]);
  EXPECT_FALSE(serial.changed);

  // 线程数为 3 时三类 kernel 各自在一条线程上执行，同类的 kernel 共用同一条线程。
  ThreadAssignment parallel;
  ASSERT_NO_FATAL_FAILURE(RunAndRecordThreads(record, "3", chain, "Parallel", parallel));
  ASSERT_NE(parallel.thread[0], 0UL);
  ASSERT_NE(parallel.thread[1], 0UL);
  ASSERT_NE(parallel.thread[2], 0UL);
  EXPECT_NE(parallel.thread[1], parallel.thread[0]);
  EXPECT_NE(parallel.thread[2], parallel.thread[0]);
  EXPECT_NE(parallel.thread[2], parallel.thread[1]);
  EXPECT_FALSE(parallel.changed);
}
}  // namespace
}  // namespace gert
