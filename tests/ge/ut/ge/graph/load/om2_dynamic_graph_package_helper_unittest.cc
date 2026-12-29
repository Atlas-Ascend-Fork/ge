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
#include <dlfcn.h>
#include <limits>
#include <optional>
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/common_collector_utils.h"
#include "common/om2/dynamic_codegen/execute_graph_dependencies.h"
#include "common/om2/dynamic_codegen/multithread_schedule_desc.h"
#include "framework/common/gert_model_data_utils.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "faker/kernel_run_context_facker.h"
#include "stub/gert_runtime_stub.h"
#include "om2_package_test_utils.h"
#include "om2_compile_stub.h"

#include "framework/common/helper/om2_package_helper.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/graph.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph_metadef/graph/stage/stage_splitter.h"
#include "register/core_num_utils.h"
#include "register/kernel_registry.h"

namespace ge {
namespace {
void SetEmptyModelIo(ExecuteGraph &graph) {
  ASSERT_TRUE(AttrUtils::SetListTensor(graph, gert::attr::kModelInputs, std::vector<GeTensor>{}));
  ASSERT_TRUE(AttrUtils::SetListTensor(graph, gert::attr::kModelOutputs, std::vector<GeTensor>{}));
}
}  // namespace

TEST(Om2GraphPackageHelperUT, GraphFacadeRejectsInvalidAndComputeGraphs) {
  gert::GertModelData data;
  data.manifest = std::make_unique<gert::GertModelDataManifest>();
  const auto *original = data.manifest.get();
  Graph invalid("invalid_execute", C_GRAPH_EXECUTE);
  EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(invalid, data), SUCCESS);
  Graph compute("compute");
  ASSERT_EQ(compute.SetValid(), GRAPH_SUCCESS);
  EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(compute, data), SUCCESS);
  EXPECT_EQ(data.manifest.get(), original);
  EXPECT_TRUE(data.models.empty());
}

TEST(Om2GraphPackageHelperUT, RejectsOutputCountMismatch) {
  gert::GertRuntimeStub stub;
  auto graph = std::make_shared<ExecuteGraph>("registered_outputs");
  SetEmptyModelIo(*graph);
  auto desc = std::make_shared<OpDesc>("producer", "PlainOp");
  ASSERT_EQ(desc->AddOutputDesc("y", GeTensorDesc(GeShape({1}), FORMAT_ND, DT_FLOAT)), GRAPH_SUCCESS);
  auto *node = graph->AddNode(desc);
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(ExecuteGraphUtils::SetGraphOutputs(graph.get(), {{node, 0}}), GRAPH_SUCCESS);
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  const auto node_count = graph->GetDirectNodesSize();
  gert::GertModelData data;
  data.manifest = std::make_unique<gert::GertModelDataManifest>();
  const auto *original = data.manifest.get();
  // 登记了一个输出，但模型描述声明零输出，应在阶段拆分前失败。
  stub.GetSlogStub().Clear();
  EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, "Model output descriptions do not match outputs"), -1);
  EXPECT_EQ(graph->GetDirectNodesSize(), node_count);
  EXPECT_TRUE(graph->GetAllSubgraphs().empty());
  EXPECT_EQ(data.manifest.get(), original);
  EXPECT_TRUE(data.models.empty());
}

TEST(Om2GraphPackageHelperUT, MissingModelMetadataLeavesOutputUntouched) {
  gert::GertRuntimeStub stub;
  for (const auto *missing : {gert::attr::kModelInputs, gert::attr::kModelOutputs}) {
    SCOPED_TRACE(missing);
    auto graph = std::make_shared<ExecuteGraph>("missing_metadata");
    ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
    ASSERT_EQ(graph->DelAttr(missing), GRAPH_SUCCESS);
    const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
    ASSERT_NE(facade, nullptr);
    gert::GertModelData data;
    data.manifest = std::make_unique<gert::GertModelDataManifest>();
    const auto *original = data.manifest.get();
    stub.GetSlogStub().Clear();
    EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
    EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, missing), -1);
    EXPECT_EQ(data.manifest.get(), original);
    EXPECT_TRUE(graph->GetDirectNode().empty());
  }
}

TEST(Om2GraphPackageHelperUT, InvalidStageDoesNotMutateSourceGraph) {
  auto graph = std::make_shared<ExecuteGraph>("invalid_stage");
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  SetEmptyModelIo(*graph);
  auto *node = graph->AddNode(std::make_shared<OpDesc>("op", "NoOp"));
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(AttrUtils::SetStr(node->GetOpDescPtr(), gert::attr::kStage, "invalid"));
  gert::GertModelData data;
  EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  EXPECT_EQ(graph->GetDirectNodesSize(), 1U);
  EXPECT_TRUE(graph->GetAllSubgraphs().empty());
  EXPECT_EQ(node->GetExtendInfo()->GetOwnerGraphBarePtr(), graph.get());
  EXPECT_TRUE(data.models.empty());
}

TEST(Om2GraphPackageHelperUT, InvalidSourceJsonKeepsGraphAvailableForCorrection) {
  auto graph = std::make_shared<ExecuteGraph>("in_place_graph");
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  SetEmptyModelIo(*graph);
  auto *node = graph->AddNode(std::make_shared<OpDesc>("op", "NoOp"));
  ASSERT_NE(node, nullptr);
  // 在图已拆分之后校验节点 JSON。
  ASSERT_TRUE(AttrUtils::SetStr(node->GetOpDescBarePtr(), gert::attr::kSourceOp, "{}"));
  gert::GertModelData data;
  data.manifest = std::make_unique<gert::GertModelDataManifest>();
  const auto *original = data.manifest.get();
  EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  EXPECT_EQ(graph->GetDirectNodesSize(), 1U);
  EXPECT_TRUE(graph->GetAllSubgraphs().empty());
  EXPECT_EQ(node->GetExtendInfo()->GetOwnerGraphBarePtr(), graph.get());
  EXPECT_EQ(data.manifest.get(), original);
  EXPECT_TRUE(data.models.empty());
}

namespace {
// This fixture observes assembly only. Its test Kernel declares Tensor ports without
// performing a calculation; numerical execution is covered in the route generator ST.
class AssemblyPortsCodeBuilder : public gert::om2::KernelCodeBuilder {
 public:
  gert::om2::KernelImplType GetImplType() const override {
    return gert::om2::KernelImplType::kRunFuncImpl;
  }
  graphStatus Collect(const gert::om2::KernelCollectContext &context, gert::om2::KernelProgramInfo &info) override {
    using namespace gert::om2;
    if (InitKernelProgramInfo(context, OutputCreatePolicy::kGraphBound, false, info) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }
    std::vector<KernelInputPortInfo> ports;
    for (size_t i = 0U; i < context.input_chain_indices.size(); ++i) {
      ports.push_back({"tensor_" + std::to_string(i), Om2ValueType::kGertTensorPtr});
    }
    if (SetInputPortInfos(context, ports, info) != GRAPH_SUCCESS) {
      return GRAPH_FAILED;
    }
    return SetOutputPortInfos(context, {}, info);
  }
};
REGISTER_KERNEL_CODE_BUILDER("Om2TestAssemblyPorts", AssemblyPortsCodeBuilder);
uint32_t RunAssemblyPorts(gert::KernelContext *) {
  return GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2TestAssemblyPorts).RunFunc(RunAssemblyPorts);

void AddModelOutput(const std::shared_ptr<ExecuteGraph> &graph) {
  // Use the actual RT2 output-buffer protocol: the registered OutputData shell
  // is consumed by a side-effect kernel, which StageSplitter links to NetOutput.
  GeTensorDesc output_desc(GeShape({2}), FORMAT_ND, DT_UINT8);
  output_desc.SetName("output");
  ASSERT_TRUE(AttrUtils::SetListTensor(*graph, gert::attr::kModelOutputs, {GeTensor(output_desc)}));
  auto shell = std::make_shared<OpDesc>("output_shell", "OutputData");
  ASSERT_EQ(shell->AddOutputDesc(output_desc), GRAPH_SUCCESS);
  auto consumer = std::make_shared<OpDesc>("output_writer", "Om2TestAssemblyPorts");
  ASSERT_EQ(consumer->AddInputDesc(output_desc), GRAPH_SUCCESS);
  auto *output_node = graph->AddNode(shell);
  auto *writer = graph->AddNode(consumer);
  ASSERT_NE(output_node, nullptr);
  ASSERT_NE(writer, nullptr);
  ASSERT_NE(graph->AddEdge(output_node, 0, writer, 0), nullptr);
  ASSERT_EQ(ExecuteGraphUtils::SetGraphOutputs(graph.get(), {{output_node, 0}}), GRAPH_SUCCESS);
}

void ExpectResourceFailure(const std::shared_ptr<ExecuteGraph> &graph, const char *expected_log) {
  ASSERT_NO_FATAL_FAILURE(AddModelOutput(graph));
  gert::GertRuntimeStub runtime_stub;
  gert::GertModelData data;
  gert::InitGertModelData(data);
  gert::InitGertModelDataUnit(data);
  data.manifest->model_num = 19U;
  const auto *manifest = data.manifest.get();
  const auto *unit = data.models[0].get();
  const auto *constants = data.constants.get();
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  runtime_stub.GetSlogStub().Clear();
  EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  EXPECT_NE(runtime_stub.GetSlogStub().FindLog(DLOG_ERROR, expected_log), -1);
  // Resource binding operates on private views, including on failure.
  EXPECT_EQ(graph->GetAllSubgraphs().size(), 0U);
  EXPECT_EQ(data.manifest.get(), manifest);
  EXPECT_EQ(data.manifest->model_num, 19U);
  ASSERT_EQ(data.models.size(), 1U);
  EXPECT_EQ(data.models[0].get(), unit);
  EXPECT_EQ(data.constants.get(), constants);
  EXPECT_TRUE(data.models[0]->runtime->source_artifacts.empty());
  EXPECT_EQ(data.models[0]->runtime->so_artifact.data_size, 0U);
}

using Om2DynamicGraphAssemblyUT = om2_test::DynamicPackageTest;
}  // namespace

TEST(Om2GraphPackageHelperUT, CustomKernelWithoutLibraryPathDoesNotPublishOutput) {
  auto graph = std::make_shared<ExecuteGraph>("incomplete_custom_kernel");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  const auto desc = std::make_shared<OpDesc>("custom", "CustomKernelWithoutSoPath");
  ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomRunFuncSymbol, "RunCustomKernel"));
  ASSERT_NE(graph->AddNode(desc), nullptr);
  ExpectResourceFailure(graph, "Custom kernel custom is missing its shared library path");
}

TEST(Om2GraphPackageHelperUT, CustomKernelWithUnreachableLibraryIsRejected) {
  auto graph = std::make_shared<ExecuteGraph>("custom_kernel_unreachable_library");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  const auto desc = std::make_shared<OpDesc>("custom", "CustomKernelBadLibrary");
  ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomKernelSoPath, "/nonexistent_dir_xyz/libcustom_kernel.so"));
  ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomRunFuncSymbol, "RunCustomKernel"));
  ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomOutputsCreatorSymbol, "CreateCustomKernelOutputs"));
  ASSERT_NE(graph->AddNode(desc), nullptr);
  ExpectResourceFailure(graph, "Failed to load custom kernel library");
}

namespace {
ge::FastNode *AddLoadableCustomKernel(const std::shared_ptr<ExecuteGraph> &graph, const char *name, const char *so_path,
                                      const char *category = nullptr, const char *outputs_creator = nullptr) {
  const auto desc = std::make_shared<OpDesc>(name, "Om2CustomKernelForRegistration");
  if (!AttrUtils::SetStr(desc, gert::attr::kCustomKernelSoPath, so_path) ||
      !AttrUtils::SetStr(desc, gert::attr::kCustomRunFuncSymbol, "GetFakeCustomOpSoMark") ||
      ((outputs_creator != nullptr) &&
       !AttrUtils::SetStr(desc, gert::attr::kCustomOutputsCreatorSymbol, outputs_creator)) ||
      ((category != nullptr) && !AttrUtils::SetStr(desc, gert::attr::kCustomKernelCategory, category))) {
    return nullptr;
  }
  return graph->AddNode(desc);
}

// 保留实际的注册和模型组装流程，用编译桩替代生成代码的外部编译。
void BuildCustomKernelModel(const char *name, const char *category, const char *outputs_creator = nullptr) {
  om2_test::Om2CompileStub compiler;
  auto graph = std::make_shared<ExecuteGraph>("custom_kernel_category");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  ASSERT_NE(AddLoadableCustomKernel(graph, name, FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH, category, outputs_creator),
            nullptr);
  ASSERT_NO_FATAL_FAILURE(AddModelOutput(graph));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
}
}  // namespace

TEST(Om2GraphPackageHelperUT, CustomKernelFromLoadableLibraryRegistersThenConflicts) {
  constexpr const char *name = "CustomKernelLoadableSo";
  constexpr const char *creator = "CreateFakeKernelOutputs";
  // 重复构建同一声明后，注册的输出创建函数仍能初始化输出。
  for (size_t i = 0U; i < 2U; ++i) {
    ASSERT_NO_FATAL_FAILURE(BuildCustomKernelModel(name, nullptr, creator));
    const auto *funcs = gert::KernelRegistry::GetInstance().FindKernelFuncs(name);
    ASSERT_NE(funcs, nullptr);
    ASSERT_NE(funcs->outputs_creator, nullptr);
    auto holder = gert::KernelRunContextFaker().KernelIONum(0U, 1U).KernelName(name).Build();
    ASSERT_EQ(funcs->outputs_creator(nullptr, holder.GetContext<gert::KernelContext>()), GRAPH_SUCCESS);
    EXPECT_EQ(holder.value_holder[0].GetValue<int64_t>(), 11);
  }

  auto conflict = std::make_shared<ExecuteGraph>("custom_kernel_conflicting_library");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*conflict));
  ASSERT_NE(AddLoadableCustomKernel(conflict, name, FAKE_CUSTOM_OP_CONFLICT_SO_B_PATH, nullptr, creator), nullptr);
  ExpectResourceFailure(conflict, "Conflicting custom registration metadata for kernel CustomKernelLoadableSo");
}

TEST(Om2GraphPackageHelperUT, CustomKernelWithUnresolvableSymbolsIsRejected) {
  struct BadSymbolCase {
    const char *run_func_symbol;
    const char *expected_log;
  };
  const BadSymbolCase cases[] = {
      {"NoSuchRunFuncXyz", "Failed to resolve custom RunFunc"},
      {"GetFakeCustomOpSoMark", "Failed to resolve custom OutputsCreator"},
  };
  for (const auto &bad_case : cases) {
    SCOPED_TRACE(bad_case.run_func_symbol);
    auto graph = std::make_shared<ExecuteGraph>("custom_kernel_bad_symbols");
    ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
    const auto desc = std::make_shared<OpDesc>("custom", "CustomKernelBadSymbols");
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomKernelSoPath, FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH));
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomRunFuncSymbol, bad_case.run_func_symbol));
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomOutputsCreatorSymbol, "NoSuchCreatorXyz"));
    ASSERT_NE(graph->AddNode(desc), nullptr);
    ExpectResourceFailure(graph, bad_case.expected_log);
  }
}

TEST(Om2GraphPackageHelperUT, CustomKernelCategoryIsConvertedToCriticalSection) {
  struct CategoryCase {
    const char *category;
    const char *critical_section;
    const char *unknown;  // 期望出现在警告中的类别名，空指针表示不期望警告
  };
  const CategoryCase cases[] = {
      {"launch", "launch", nullptr},
      {"memory", "memory", nullptr},
      {"tiling", "", nullptr},
      {"infer_shape", "", nullptr},
      {"memory,launch", "launch", nullptr},
      {"memory,tiling", "memory", nullptr},
      {" memory , launch ", "launch", nullptr},
      {"launch,,launch", "launch", nullptr},
      {"launchh,memory", "memory", "launchh"},
      {"launchh", "", "launchh"},
  };
  gert::GertRuntimeStub runtime_stub;
  runtime_stub.GetSlogStub().SetLevel(DLOG_WARN);
  // 已加载的自定义 kernel 在进程内缓存，警告只在首次加载时打印。每轮执行使用不同的 kernel 名，
  // 日志断言在重复执行时仍然成立。
  static size_t round = 0U;
  const std::string prefix = "CustomKernelCategory" + std::to_string(round++) + "_";
  size_t index = 0U;
  for (const auto &item : cases) {
    SCOPED_TRACE(item.category);
    const std::string name = prefix + std::to_string(index++);
    ASSERT_NO_FATAL_FAILURE(BuildCustomKernelModel(name.c_str(), item.category));
    const auto *info = gert::KernelRegistry::GetInstance().FindKernelInfo(name);
    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->critical_section, item.critical_section);
    const std::string warning = "Custom kernel " + name + " has unknown category";
    EXPECT_EQ(runtime_stub.GetSlogStub().FindLog(DLOG_WARN, warning.c_str()) != -1, item.unknown != nullptr);
    if (item.unknown != nullptr) {
      EXPECT_NE(runtime_stub.GetSlogStub().FindLog(DLOG_WARN, (warning + " " + item.unknown + ",").c_str()), -1);
    }
  }
}

TEST(Om2GraphPackageHelperUT, CustomKernelWithDifferentCategoryDeclarationsIsRejected) {
  ASSERT_NO_FATAL_FAILURE(BuildCustomKernelModel("CustomKernelCategoryConflict", "launch"));
  auto conflict = std::make_shared<ExecuteGraph>("custom_kernel_category_conflict");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*conflict));
  ASSERT_NE(
      AddLoadableCustomKernel(conflict, "CustomKernelCategoryConflict", FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH, "memory"),
      nullptr);
  ExpectResourceFailure(conflict, "Conflicting custom registration metadata for kernel CustomKernelCategoryConflict");
}

namespace {
// 把动态库中以 symbol 为符号名的函数，按给定的并发声明值直接登记到注册表，
// 模拟通过非自定义 kernel 的途径登记同名条目的情况。返回登记的函数指针，失败时返回 nullptr。
gert::KernelRegistry::KernelFunc RegisterNatively(const char *name, const char *symbol, const char *critical_section,
                                                  gert::KernelRegistry::CreateOutputsFunc outputs_creator = nullptr) {
  // 保留动态库的加载引用，使原生注册的函数指针在首次构建之前有效。
  static const std::unique_ptr<void, int (*)(void *)> library(
      dlopen(FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH, RTLD_NOW | RTLD_LOCAL), dlclose);
  if (library == nullptr) {
    return nullptr;
  }
  auto *const entry = dlsym(library.get(), symbol);
  if (entry == nullptr) {
    return nullptr;
  }
  const auto run_func = reinterpret_cast<gert::KernelRegistry::KernelFunc>(entry);
  gert::KernelRegistry::KernelFuncs funcs{};
  funcs.run_func = run_func;
  funcs.outputs_creator = outputs_creator;
  gert::KernelRegistry::GetInstance().RegisterKernel(name, {funcs, critical_section});
  return run_func;
}
}  // namespace

// 与现有注册项的类别冲突时应拒绝构建，修正类别后可在同一进程重试。
TEST(Om2GraphPackageHelperUT, RetriesCustomKernelAfterCategoryConflictWithRegisteredEntry) {
  static size_t round = 0U;
  const std::string name = "CustomKernelNativelyRegisteredWithoutCategory" + std::to_string(round++);
  ASSERT_NE(RegisterNatively(name.c_str(), "GetFakeCustomOpSoMark", ""), nullptr);
  auto graph = std::make_shared<ExecuteGraph>("custom_kernel_category_conflicts_with_registry");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  ASSERT_NE(AddLoadableCustomKernel(graph, name.c_str(), FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH, "memory"), nullptr);
  ASSERT_NO_FATAL_FAILURE(ExpectResourceFailure(graph, ("Conflicting critical section for kernel " + name).c_str()));

  ASSERT_NO_FATAL_FAILURE(BuildCustomKernelModel(name.c_str(), nullptr));
}

// 同名原生注册项没有输出创建函数时，不能跳过节点声明的初始化。去掉声明后可以复用原注册项。
TEST(Om2GraphPackageHelperUT, RetriesCustomKernelAfterOutputsCreatorConflictWithRegisteredEntry) {
  static size_t round = 0U;
  const std::string name = "CustomKernelNativelyRegisteredWithoutCreator" + std::to_string(round++);
  const auto registered = RegisterNatively(name.c_str(), "GetFakeCustomOpSoMark", "memory");
  ASSERT_NE(registered, nullptr);
  auto graph = std::make_shared<ExecuteGraph>("custom_kernel_missing_registered_creator");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  ASSERT_NE(AddLoadableCustomKernel(graph, name.c_str(), FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH, "memory",
                                    "CreateFakeKernelOutputs"),
            nullptr);
  ASSERT_NO_FATAL_FAILURE(ExpectResourceFailure(graph, ("Conflicting OutputsCreator for kernel " + name).c_str()));
  const auto *const info = gert::KernelRegistry::GetInstance().FindKernelInfo(name);
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->func.run_func, registered);
  EXPECT_EQ(info->func.outputs_creator, nullptr);
  EXPECT_EQ(info->critical_section, "memory");

  ASSERT_NO_FATAL_FAILURE(BuildCustomKernelModel(name.c_str(), "memory"));
}

// 节点未声明输出创建函数或声明了自己的函数时，都不能复用原生注册的另一个函数。
TEST(Om2GraphPackageHelperUT, CustomKernelDoesNotReuseNativeOutputsCreator) {
  const gert::KernelRegistry::CreateOutputsFunc native_creator = [](const FastNode *, gert::KernelContext *) {
    return GRAPH_SUCCESS;
  };
  const char *const creators[] = {nullptr, "CreateFakeKernelOutputs"};
  for (const auto *creator : creators) {
    const char *name = creator == nullptr ? "CustomKernelWithoutCreator" : "CustomKernelWithDifferentCreator";
    SCOPED_TRACE(name);
    const auto registered = RegisterNatively(name, "GetFakeCustomOpSoMark", "", native_creator);
    ASSERT_NE(registered, nullptr);
    auto graph = std::make_shared<ExecuteGraph>("custom_kernel_conflicting_native_creator");
    ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
    ASSERT_NE(AddLoadableCustomKernel(graph, name, FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH, nullptr, creator), nullptr);
    ExpectResourceFailure(graph, "Conflicting OutputsCreator for kernel");
    const auto *const funcs = gert::KernelRegistry::GetInstance().FindKernelFuncs(name);
    ASSERT_NE(funcs, nullptr);
    EXPECT_EQ(funcs->run_func, registered);
    EXPECT_EQ(funcs->outputs_creator, native_creator);
  }
}

// 注册表中已经有同名的其他实现时，自定义 kernel 不覆盖它，模型生成失败，已有的条目保持不变。
TEST(Om2GraphPackageHelperUT, CustomKernelDoesNotOverrideKernelWithDifferentImplementation) {
  constexpr const char *const name = "CustomKernelConflictsWithOtherImplementation";
  // 自定义 kernel 的执行函数是 GetFakeCustomOpSoMark，这里登记的是同一个动态库中的另一个函数。
  const auto registered = RegisterNatively(name, "GetRegisteredCustomOpCreators", "");
  ASSERT_NE(registered, nullptr);
  auto graph = std::make_shared<ExecuteGraph>("custom_kernel_conflicts_with_other_implementation");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  ASSERT_NE(AddLoadableCustomKernel(graph, name, FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH), nullptr);
  ExpectResourceFailure(graph, "Failed to register custom kernel CustomKernelConflictsWithOtherImplementation");
  const auto *const info = gert::KernelRegistry::GetInstance().FindKernelInfo(name);
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->func.run_func, registered);
}

TEST(Om2GraphPackageHelperUT, StageInputContinuityIsRelaxedOnlyForDeferredBindings) {
  struct Feed {
    const char *type;
    StageKind stage;
    StageInputClass input_class;
  };
  const Feed feeds[]{
      {"ConstData", StageKind::kInit, StageInputClass::kLoad},
      {"Data", StageKind::kMain, StageInputClass::kExecute},
  };
  for (const auto &feed : feeds) {
    SCOPED_TRACE(feed.type);
    for (const bool defer : {false, true}) {
      SCOPED_TRACE(defer);
      for (const int64_t second_index : {1, 2}) {
        ExecuteGraph graph("stage_feed_indices");
        const GeTensorDesc port(GeShape({1}), FORMAT_ND, DT_UINT8);
        for (const int64_t index : {int64_t{0}, second_index}) {
          auto desc = std::make_shared<OpDesc>("input_" + std::to_string(index), feed.type);
          ASSERT_EQ(desc->AddOutputDesc(port), GRAPH_SUCCESS);
          ASSERT_TRUE(AttrUtils::SetInt(desc, gert::attr::kIndex, index));
          ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kStage, StageKindToString(feed.stage)));
          ASSERT_NE(graph.AddNode(desc), nullptr);
        }
        StagePlan plan;
        ASSERT_EQ(StageAnalyzer(graph).Analyze(plan), GRAPH_SUCCESS);
        StageSplitter splitter(graph, defer);
        const auto status = splitter.Split(plan, {});
        if (defer || second_index == 1) {
          ASSERT_EQ(status, GRAPH_SUCCESS);
          const auto &bindings = splitter.GetInputBindings(feed.stage, feed.input_class);
          ASSERT_EQ(bindings.size(), 2U);
          EXPECT_EQ(bindings[0].index, 0);
          EXPECT_EQ(bindings[1].index, second_index);
        } else {
          EXPECT_NE(status, GRAPH_SUCCESS);
          EXPECT_TRUE(graph.GetAllSubgraphs().empty());
        }
      }
    }
  }
}

// E-01: the public route performs real collection and source generation.
// Verify caller IO order, declaration-order weight numbering and exact binary payloads.
void AddAssemblyPortDescs(OpDesc &ports, OpDesc &output_shell, const GeTensorDesc &first_desc,
                          const GeTensorDesc &second_desc) {
  for (const auto &desc : {first_desc, second_desc}) {
    ASSERT_EQ(ports.AddInputDesc(desc), GRAPH_SUCCESS);
    ASSERT_EQ(output_shell.AddOutputDesc(desc), GRAPH_SUCCESS);
  }
  for (const auto &desc : {first_desc, second_desc}) {
    ASSERT_EQ(ports.AddInputDesc(desc), GRAPH_SUCCESS);
  }
}

void CheckAssembledModel(const gert::GertModelData &data, const std::vector<uint8_t> &binary_bytes) {
  ASSERT_EQ(data.models.size(), 1U);
  const auto &model = *data.models[0];
  EXPECT_EQ(gert::GetGertModelExecutionType(model), gert::GertModelExecutionType::kDynamic);
  EXPECT_EQ(model.debug, nullptr);
  ASSERT_NE(model.model_meta, nullptr);
  ASSERT_EQ(model.model_meta->input_desc.size(), 2U);
  ASSERT_EQ(model.model_meta->output_desc.size(), 2U);
  EXPECT_STREQ(gert::GertGetStr(model.model_meta->input_desc[0].name), "float_input");
  EXPECT_STREQ(gert::GertGetStr(model.model_meta->input_desc[1].name), "int_input");
  EXPECT_EQ(model.model_meta->input_desc[0].data_type, DT_FLOAT);
  EXPECT_EQ(model.model_meta->input_desc[1].shape, std::vector<int64_t>({3}));
  EXPECT_STREQ(gert::GertGetStr(model.model_meta->output_desc[0].name), "second_result");
  EXPECT_STREQ(gert::GertGetStr(model.model_meta->output_desc[1].name), "first_result");
  EXPECT_EQ(model.model_meta->output_desc[0].data_type, DT_INT32);
  EXPECT_EQ(model.model_meta->output_desc[1].shape, std::vector<int64_t>({2}));
  ASSERT_NE(data.constants, nullptr);
  EXPECT_TRUE(data.constants->constants_data.empty());
  EXPECT_EQ(data.so_bins, nullptr);
  ASSERT_EQ(data.kernels->binaries.size(), 1U);
  ASSERT_EQ(data.kernels->binaries[0]->data_size, binary_bytes.size());
  EXPECT_EQ(std::memcmp(data.kernels->binaries[0]->data.get(), binary_bytes.data(), binary_bytes.size()), 0);
  EXPECT_GT(model.runtime->so_artifact.data_size, 0U);
  EXPECT_FALSE(model.runtime->source_artifacts.empty());
}

TEST_F(Om2DynamicGraphAssemblyUT, AssemblesOrderedIoAndGraphBinaryThroughPublicEntry) {
  om2_test::Om2CompileStub compiler;
  auto graph = std::make_shared<ExecuteGraph>("external_assembly");
  const GeTensorDesc first_desc(GeShape({2}), FORMAT_ND, DT_FLOAT);
  const GeTensorDesc second_desc(GeShape({3}), FORMAT_ND, DT_INT32);
  const auto named_tensor = [](GeTensorDesc desc, const char *name) {
    desc.SetName(name);
    return GeTensor(desc);
  };
  ASSERT_TRUE(
      AttrUtils::SetListTensor(*graph, gert::attr::kModelInputs,
                               {named_tensor(first_desc, "float_input"), named_tensor(second_desc, "int_input")}));
  ASSERT_TRUE(
      AttrUtils::SetListTensor(*graph, gert::attr::kModelOutputs,
                               {named_tensor(second_desc, "second_result"), named_tensor(first_desc, "first_result")}));
  auto first = std::make_shared<OpDesc>("first_input", "Data");
  auto second = std::make_shared<OpDesc>("second_input", "Data");
  ASSERT_EQ(first->AddOutputDesc(first_desc), GRAPH_SUCCESS);
  ASSERT_EQ(second->AddOutputDesc(second_desc), GRAPH_SUCCESS);
  ASSERT_TRUE(AttrUtils::SetInt(first, "index", 0));
  ASSERT_TRUE(AttrUtils::SetInt(second, "index", 1));
  auto *first_node = graph->AddNode(first);
  auto *second_node = graph->AddNode(second);
  ASSERT_NE(first_node, nullptr);
  ASSERT_NE(second_node, nullptr);
  auto ports = std::make_shared<OpDesc>("ports", "Om2TestAssemblyPorts");
  auto output_shell = std::make_shared<OpDesc>("output_shell", "OutputData");
  ASSERT_NO_FATAL_FAILURE(AddAssemblyPortDescs(*ports, *output_shell, first_desc, second_desc));
  auto *output_node = graph->AddNode(output_shell);
  ASSERT_NE(output_node, nullptr);
  auto *ports_node = graph->AddNode(ports);
  ASSERT_NE(ports_node, nullptr);
  ASSERT_NE(graph->AddEdge(first_node, 0, ports_node, 0), nullptr);
  ASSERT_NE(graph->AddEdge(second_node, 0, ports_node, 1), nullptr);
  for (int32_t i = 0; i < 2; ++i) {
    ASSERT_NE(graph->AddEdge(output_node, i, ports_node, 2 + i), nullptr);
  }
  ASSERT_EQ(ExecuteGraphUtils::SetGraphOutputs(graph.get(), {{output_node, 1}, {output_node, 0}}), GRAPH_SUCCESS);
  ASSERT_TRUE(AttrUtils::SetListStr(*graph, gert::attr::kBinaryIds, {"binary"}));
  ASSERT_TRUE(AttrUtils::SetStr(*graph, std::string(gert::attr::kBinaryPrefix) + "binary.name", "probe.o"));
  const std::vector<uint8_t> binary_bytes{0x7fU, 0U, 0x22U, 0x5cU};
  const GeTensor binary(GeTensorDesc(GeShape({4}), FORMAT_ND, DT_UINT8), binary_bytes);
  ASSERT_TRUE(AttrUtils::SetTensor(*graph, std::string(gert::attr::kBinaryPrefix) + "binary.content", binary));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  ASSERT_NO_FATAL_FAILURE(CheckAssembledModel(data, binary_bytes));
}
TEST(Om2GraphPackageHelperUT, IgnoresExternalComputeNodeIndexBeforeScheduling) {
  gert::GertRuntimeStub stub;
  om2_test::Om2CompileStub compiler;
  auto graph = std::make_shared<ExecuteGraph>("external_index");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  auto *node = graph->AddNode(std::make_shared<OpDesc>("noop", "NoOp"));
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(AttrUtils::SetInt(node->GetOpDescBarePtr(), gert::kComputeNodeIndex, -1));
  ASSERT_NO_FATAL_FAILURE(AddModelOutput(graph));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  int64_t caller_index = 0;
  ASSERT_TRUE(AttrUtils::GetInt(node->GetOpDescBarePtr(), gert::kComputeNodeIndex, caller_index));
  EXPECT_EQ(caller_index, -1);  // Only the private copies discard this untrusted index.
}

TEST(Om2GraphPackageHelperUT, ExternalExecuteGraphDoesNotSetModelStreamCoreLimits) {
  gert::GertRuntimeStub stub;
  om2_test::Om2CompileStub compiler;
  auto graph = std::make_shared<ExecuteGraph>("external_core_limits");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  ASSERT_NO_FATAL_FAILURE(AddModelOutput(graph));
  ASSERT_TRUE(AttrUtils::SetBool(*graph, "need_set_stream_core_limits", true));
  ASSERT_TRUE(AttrUtils::SetStr(*graph, AICORE_NUM, "7"));
  ASSERT_TRUE(AttrUtils::SetStr(*graph, kVectorCoreNum, "13"));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);

  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  ASSERT_NO_FATAL_FAILURE(om2_test::ExpectStreamCoreLimitSource(data, -1, -1));
}

TEST(Om2GraphPackageHelperUT, ExternalExecuteGraphDoesNotSetModelDeterministicConfig) {
  gert::GertRuntimeStub stub;
  om2_test::Om2CompileStub compiler;
  auto graph = std::make_shared<ExecuteGraph>("external_deterministic_config");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  ASSERT_NO_FATAL_FAILURE(AddModelOutput(graph));
  ASSERT_TRUE(AttrUtils::SetInt(*graph, DETERMINISTIC, 1));
  ASSERT_TRUE(AttrUtils::SetInt(*graph, DETERMINISTIC_LEVEL, 2));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);

  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  ASSERT_NO_FATAL_FAILURE(om2_test::ExpectDeterministicSource(data, std::nullopt));
}

// 上下文和节点名称不同时，按上下文中的名称调用已注册的输出创建函数。
TEST(Om2GraphPackageHelperUT, CustomOutputsCreatorUsesContextNameBeforeNodeName) {
  constexpr const char *name = "CustomOutputsFromContext";
  ASSERT_NO_FATAL_FAILURE(BuildCustomKernelModel(name, nullptr, "CreateFakeKernelOutputs"));
  const auto *funcs = gert::KernelRegistry::GetInstance().FindKernelFuncs(name);
  ASSERT_NE(funcs, nullptr);
  ASSERT_NE(funcs->outputs_creator, nullptr);

  ExecuteGraph graph("creator_context");
  auto *node = graph.AddNode(std::make_shared<OpDesc>("UnregisteredNode", "Om2CustomKernelForRegistration"));
  ASSERT_NE(node, nullptr);
  auto holder = gert::KernelRunContextFaker().KernelIONum(0U, 1U).KernelName(name).Build();
  ASSERT_EQ(funcs->outputs_creator(node, holder.GetContext<gert::KernelContext>()), GRAPH_SUCCESS);
  EXPECT_EQ(holder.value_holder[0].GetValue<int64_t>(), 11);

  // 上下文给出了未注册的名称，即使类型和节点名都能匹配，也不能改用它们查找。
  auto *registered = graph.AddNode(std::make_shared<OpDesc>(name, "Om2CustomKernelForRegistration"));
  ASSERT_NE(registered, nullptr);
  auto unknown = gert::KernelRunContextFaker().KernelIONum(0U, 1U).KernelName("UnknownKernel").KernelType(name).Build();
  EXPECT_EQ(funcs->outputs_creator(registered, unknown.GetContext<gert::KernelContext>()), GRAPH_FAILED);
}

// 上下文缺少扩展信息时只按节点名查找，节点类型与已注册名称相同也不能命中。
TEST(Om2GraphPackageHelperUT, CustomOutputsCreatorFallsBackToNodeNameOnly) {
  constexpr const char *name = "CustomOutputsFromNode";
  ASSERT_NO_FATAL_FAILURE(BuildCustomKernelModel(name, nullptr, "CreateFakeKernelOutputs"));
  const auto *funcs = gert::KernelRegistry::GetInstance().FindKernelFuncs(name);
  ASSERT_NE(funcs, nullptr);
  ASSERT_NE(funcs->outputs_creator, nullptr);

  ExecuteGraph graph("creator_node");
  auto *node = graph.AddNode(std::make_shared<OpDesc>(name, "Om2CustomKernelForRegistration"));
  auto *unknown = graph.AddNode(std::make_shared<OpDesc>("UnregisteredNode", name));
  ASSERT_NE(node, nullptr);
  ASSERT_NE(unknown, nullptr);
  auto holder = gert::BuildKernelRunContext(0U, 1U);
  holder.context->kernel_extend_info = nullptr;
  auto *context = holder.GetContext<gert::KernelContext>();
  EXPECT_EQ(funcs->outputs_creator(node, nullptr), GRAPH_PARAM_INVALID);
  EXPECT_EQ(funcs->outputs_creator(nullptr, context), GRAPH_PARAM_INVALID);
  EXPECT_EQ(funcs->outputs_creator(unknown, context), GRAPH_FAILED);
  ASSERT_EQ(funcs->outputs_creator(node, context), GRAPH_SUCCESS);
  EXPECT_EQ(holder.value_holder[0].GetValue<int64_t>(), 11);
}

namespace {
void ExpectRejectedExternalSourceUnchanged(const std::shared_ptr<ExecuteGraph> &source) {
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(source);
  ASSERT_NE(facade, nullptr);
  const auto count = source->GetAllNodes().size();
  const auto subgraphs = source->GetAllSubgraphs().size();
  const auto *parent = source->GetParentGraphBarePtr();
  const auto *parent_node = source->GetParentNodeBarePtr();
  gert::GertModelData data;
  gert::InitGertModelData(data);
  gert::InitGertModelDataUnit(data);
  data.manifest->model_num = 19U;
  const auto *manifest = data.manifest.get();
  const auto *unit = data.models[0].get();
  EXPECT_NE(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  EXPECT_EQ(source->GetAllNodes().size(), count);
  EXPECT_EQ(source->GetAllSubgraphs().size(), subgraphs);
  EXPECT_EQ(source->GetParentGraphBarePtr(), parent);
  EXPECT_EQ(source->GetParentNodeBarePtr(), parent_node);
  EXPECT_EQ(data.manifest.get(), manifest);
  EXPECT_EQ(data.manifest->model_num, 19U);
  ASSERT_EQ(data.models.size(), 1U);
  EXPECT_EQ(data.models[0].get(), unit);
  EXPECT_TRUE(data.models[0]->runtime->source_artifacts.empty());
}
}  // namespace

TEST(Om2GraphPackageHelperUT, RejectsNonRootCallerWithoutSourceOpBeforeFirstCopy) {
  gert::GertRuntimeStub stub;
  om2_test::Om2CompileStub compiler(false);
  for (uint32_t parents : {1U, 2U, 3U}) {
    SCOPED_TRACE(parents);
    auto parent = std::make_shared<ExecuteGraph>("parent");
    auto *call = parent->AddNode(std::make_shared<OpDesc>("call", "PartitionedCall"));
    ASSERT_NE(call, nullptr);
    auto source = std::make_shared<ExecuteGraph>("child");
    ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*source));
    ASSERT_NO_FATAL_FAILURE(AddModelOutput(source));
    ASSERT_NE(source->AddNode(std::make_shared<OpDesc>("effect", "NoOp")), nullptr);
    if ((parents & 1U) != 0U) {
      source->SetParentGraph(parent.get());
    }
    if ((parents & 2U) != 0U) {
      source->SetParentNode(call);
    }
    for (const auto *node : source->GetAllNodes()) {
      EXPECT_FALSE(node->GetOpDescBarePtr()->HasAttr(gert::attr::kSourceOp));
    }
    stub.GetSlogStub().Clear();
    ASSERT_NO_FATAL_FAILURE(ExpectRejectedExternalSourceUnchanged(source));
    EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, "Stage split requires a root execution graph"), -1);
  }
}

namespace {
void AddCustomBuiltinReleasePair(const std::shared_ptr<ExecuteGraph> &graph, const char *name, const char *category) {
  const std::string names[] = {std::string(name) + "_resource", name};
  const char *types[] = {"AllocMemHbm", "FreeMemory"};
  std::vector<FastNode *> nodes;
  for (size_t i = 0U; i < 2U; ++i) {
    auto desc = std::make_shared<OpDesc>(names[i], types[i]);
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kStage, "main"));
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomKernelSoPath, FAKE_CUSTOM_OP_CONFLICT_SO_A_PATH));
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomRunFuncSymbol, "GetFakeCustomOpSoMark"));
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kCustomKernelCategory, i == 0U ? "memory" : category));
    if (i == 0U) {
      ASSERT_EQ(desc->AddOutputDesc(GeTensorDesc()), GRAPH_SUCCESS);
    } else {
      ASSERT_EQ(desc->AddInputDesc(GeTensorDesc()), GRAPH_SUCCESS);
    }
    nodes.push_back(graph->AddNode(desc));
    ASSERT_NE(nodes.back(), nullptr);
  }
  ASSERT_NE(graph->AddEdge(nodes[0U], 0, nodes[1U], 0), nullptr);
}

}  // namespace

TEST(Om2GraphPackageHelperUT, CustomBuiltinTypesKeepNameRegistrationAndRolesInBothViews) {
  gert::GertRuntimeStub runtime;
  const om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  auto graph = std::make_shared<ExecuteGraph>("custom_builtin_metadata");
  ASSERT_NO_FATAL_FAILURE(SetEmptyModelIo(*graph));
  const char *names[] = {"Om2CustomBuiltinLaunch", "Om2CustomBuiltinMemory"};
  const char *categories[] = {"launch", "memory"};
  for (size_t i = 0U; i < 2U; ++i) {
    ASSERT_NO_FATAL_FAILURE(AddCustomBuiltinReleasePair(graph, names[i], categories[i]));
  }
  ASSERT_NO_FATAL_FAILURE(AddModelOutput(graph));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(graph);
  ASSERT_NE(facade, nullptr);
  om2_test::Om2CompileStub compiler;
  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  std::string_view body;
  ASSERT_NO_FATAL_FAILURE(om2_test::GetGeneratedProgramBodySource(data, body));
  EXPECT_NE(body.find("const Plan kMtPlan"), std::string_view::npos);
  std::string_view planner;
  ASSERT_NO_FATAL_FAILURE(om2_test::GetGeneratedSource(data, "runtime/multithread/om2_dyn_planner.cc", planner));
  for (const auto *name : names) {
    const auto row = planner.find(std::string("\"") + name + "\", \"FreeMemory\"");
    ASSERT_NE(row, std::string_view::npos);
    const auto end = planner.find('\n', row);
    EXPECT_NE(planner.substr(row, end - row).find("kRunFuncImpl"), std::string_view::npos);
    EXPECT_NE(planner.substr(row, end - row).find("true}"), std::string_view::npos);
  }
  EXPECT_NE(planner.find("multithread::InputRole::kMemory"), std::string_view::npos);
  EXPECT_NE(planner.find("multithread::InputRole::kLaunch"), std::string_view::npos);
}

}  // namespace ge
