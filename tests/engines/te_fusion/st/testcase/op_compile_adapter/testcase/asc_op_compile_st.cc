/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <algorithm>
#include <cstdarg>
#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "Python_stub.h"
#include "te_llt_utils.h"

#define private public
#define protected public
#include "python_adapter/py_decouple.h"
#include "tensor_engine/fusion_api.h"
#include "common/te_config_info.h"
#include "binary/binary_manager.h"
#include "binary/shape_generalization.h"
#include "python_adapter/python_adapter_manager.h"
#undef protected public
#undef private public

#include "te_fusion_base.h"
#include "common_stub.h"
#include "ge_common/ge_common_api_types.h"
#include "common/tbe_op_info_cache.h"
#include "graph/compute_graph.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/attr_utils.h"

namespace te {
namespace fusion {
namespace {
std::vector<std::string> g_importedModules;

PyObject *ImportModuleRecorderStub(const char *name) {
  g_importedModules.emplace_back(name == nullptr ? "" : name);
  return PyImport_ImportModule_Stub(name);
}

OpBuildTaskPtr MakeFuzzyTask(const BUILD_TYPE buildType) {
  auto task = std::make_shared<OpBuildTask>();
  task->buildType = buildType;
  return task;
}

bool ContainsModule(const std::string &name) {
  return std::find(g_importedModules.begin(), g_importedModules.end(), name) != g_importedModules.end();
}

int ParseFailedTaskField(PyObject *field, const char *format, ...) {
  va_list args;
  va_start(args, format);
  void *out = va_arg(args, void *);
  va_end(args);
  switch (format[0]) {
    case 'i':
      *static_cast<int *>(out) = field->msg == "status_code" ? 1 : 0;
      break;
    case 'k':
      *static_cast<uint64_t *>(out) = field->msg == "graph_id" ? 17U : 23U;
      break;
    case 's':
      *static_cast<char **>(out) = field->res.data();
      break;
    case 'O':
      *static_cast<PyObject **>(out) = field;
      break;
    default:
      return 0;
  }
  return 1;
}
}  // namespace

// asc_op_compile 的 CheckIsFuzzyBuild 只依据 task 的 buildType，不再遍历节点查 TbeOpInfo
TEST(AscOpCompileST, check_is_fuzzy_build_depends_only_on_build_type) {
  EXPECT_TRUE(BinaryManager::CheckIsFuzzyBuild(MakeFuzzyTask(FUZZILY_BUILD)));
  EXPECT_FALSE(BinaryManager::CheckIsFuzzyBuild(MakeFuzzyTask(INITIALLY_BUILD)));
  EXPECT_FALSE(BinaryManager::CheckIsFuzzyBuild(MakeFuzzyTask(ACCURATELY_BUILD)));
}

// 多节点（融合算子）场景：asc_op_compile 不支持融合泛化，直接返回 false
TEST(AscOpCompileST, generalize_ops_rejects_fusion_nodes) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("add", "Add");
  ge::Node node1(opDesc, nullptr);
  ge::Node node2(opDesc, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {&node1, &node2};
  GeneralizedResult result;
  EXPECT_FALSE(ShapeGeneralization::GeneralizeOps(task, result));
}

// 融合算子的属性匹配被裁剪，MatchAttrs 对多节点直接返回 false
TEST(AscOpCompileST, match_attrs_rejects_fusion_nodes) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("add", "Add");
  ge::Node node1(opDesc, nullptr);
  ge::Node node2(opDesc, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {&node1, &node2};
  nlohmann::json opParamsJson = nlohmann::json::object();
  nlohmann::json binJson = nlohmann::json::object();
  EXPECT_FALSE(BinaryManager::MatchAttrs(task, opParamsJson, binJson));
}

// 融合算子的 OM 二进制复用被裁剪，对多节点直接返回 false
TEST(AscOpCompileST, reuse_om_binary_rejects_fusion_nodes) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("add", "Add");
  ge::Node node1(opDesc, nullptr);
  ge::Node node2(opDesc, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {&node1, &node2};
  bool hasOmKeyId = false;
  EXPECT_FALSE(BinaryManager::Instance().ReuseOmBinaryCompileRes(task, hasOmKeyId));
}

// asc_op_compile 使用独立的 Python 模块，且不依赖 CannKB
TEST(AscOpCompileST, initialize_imports_asc_op_compile_modules) {
  g_importedModules.clear();
  HandleManager &handleManager = HandleManager::Instance();
  const auto originalImportModule = handleManager.TE_PyImport_ImportModule;
  handleManager.TE_PyImport_ImportModule = ImportModuleRecorderStub;

  PythonAdapterManager pythonAdapterManager;
  EXPECT_EQ(pythonAdapterManager.Initialize(), true);
  EXPECT_EQ(pythonAdapterManager.Finalize(), true);

  handleManager.TE_PyImport_ImportModule = originalImportModule;
  InitPyHandleStub();

  EXPECT_TRUE(ContainsModule("asc_op_compile.fusion_manager"));
  EXPECT_TRUE(ContainsModule("asc_op_compile.fusion_util"));
  EXPECT_TRUE(ContainsModule("asc_op_compile.compile_task_manager"));
  EXPECT_FALSE(ContainsModule("te_fusion.fusion_manager"));
}

// 用例描述：同名算子在两个图中编译时，结束一个会话不影响另一个图的二次泛化。
// 预置条件：两个会话均有原始和泛化算子信息，Python 接口使用测试桩。
// 测试步骤：释放第一个会话，再通过第二个图的节点查询编译信息。
// 预期结果：第一个会话的两份信息均释放，第二个会话仍选中泛化算子并同步原算子的核类型。
TEST(AscOpCompileST, finalize_session_preserves_generalized_op_in_other_graph) {
  InitPyHandleStub();
  auto graph = std::make_shared<ge::ComputeGraph>("active_graph");
  ASSERT_TRUE(ge::AttrUtils::SetStr(graph, ge::ATTR_NAME_SESSION_GRAPH_ID, "active_graph"));
  auto node = graph->AddNode(std::make_shared<ge::OpDesc>("relu", "Relu"));
  ASSERT_NE(node, nullptr);

  auto &cache = TbeOpInfoCache::Instance();
  auto finished = std::make_shared<TbeOpInfo>("relu", "", "Relu", "AIcoreEngine");
  auto active = std::make_shared<TbeOpInfo>("relu", "", "Relu", "AIcoreEngine");
  auto generalized = std::make_shared<TbeOpInfo>("relu", "", "Relu", "AIcoreEngine");
  active->SetOpCoreType("VectorCore");
  cache.UpdateTbeOpInfo("finished_graph_relu", finished);
  EXPECT_TRUE(cache.SetSecondTbeOpInfo("finished_graph_relu", finished));
  cache.UpdateTbeOpInfo("active_graph_relu", active);
  EXPECT_TRUE(cache.SetSecondTbeOpInfo("active_graph_relu", generalized));

  EXPECT_TRUE(TbeFinalizeSessionInfo("finished_graph"));
  EXPECT_EQ(cache.GetTbeOpInfo("finished_graph_relu"), nullptr);
  EXPECT_EQ(cache.GetSecondTbeOpInfo("finished_graph_relu"), nullptr);
  EXPECT_EQ(cache.GetTbeOpInfoByNode(node.get()), active);
  TbeOpInfoPtr selected;
  EXPECT_TRUE(cache.GetTbeOpInfoByNode(node.get(), selected));
  EXPECT_EQ(selected, generalized);
  EXPECT_EQ(generalized->GetOpCoreType(), "VectorCore");
  cache.FinalizeSessionInfo("active_graph");
}

// 两个编译客户端共享 Python 环境，后加入的客户端退出时不得销毁解释器。
TEST(AscOpCompileST, python_runtime_survives_secondary_client_shutdown) {
  HandleManager owner;
  HandleManager client;
  ASSERT_TRUE(owner.Initialize());
  EXPECT_TRUE(client.Initialize());
  EXPECT_TRUE(client.IsPyEnvInitBeforeTbe());
  EXPECT_EQ(client.get_py_none(), owner.get_py_none());
  EXPECT_TRUE(client.Finalize());
  EXPECT_TRUE(client.Finalize());
  EXPECT_NE(owner.TE_Py_IsInitialized(), 0);
  EXPECT_TRUE(owner.Finalize());
}

// 通过同一注册空间完成算子能力、格式及融合信息查询，校验接口不会串用回调。
TEST(AscOpCompileST, registered_operator_queries_resolve_distinct_callbacks) {
  auto graph = std::make_shared<ge::ComputeGraph>("capabilities");
  auto node = graph->AddNode(std::make_shared<ge::OpDesc>("query", "StQueryOp"));
  ASSERT_NE(node, nullptr);
  TbeOpInfo info("query", "impl", "StQueryOp", "AiCore");
  info.SetNode(node);
  auto &registries = gert::DefaultOpImplSpaceRegistryV2::GetInstance();
  auto saved = registries.GetSpaceRegistry();
  auto registry = std::make_shared<gert::OpImplSpaceRegistryV2>();
  auto functions = registry->CreateOrGetOpImpl("StQueryOp");
  ASSERT_NE(functions, nullptr);
  functions->check_support = CheckOpSupportedV2Stub;
  functions->op_select_format = OpSelectTbeFormatV2Stub;
  functions->get_op_support_info = OpGetSupportInfoV2Stub;
  functions->get_op_specific_info = OpGetSpecificInfoV2Stub;
  ASSERT_EQ(registries.SetSpaceRegistry(registry), ge::GRAPH_SUCCESS);
  CheckSupportedInfo supported;
  EXPECT_TRUE(CheckOpSupported(info, supported));
  EXPECT_EQ(supported.isSupported, FULLY_SUPPORTED);
  EXPECT_TRUE(supported.dynamicCompileStatic);
  std::string result;
  EXPECT_TRUE(SelectTbeOpFormat(info, result));
  EXPECT_EQ(result, "FLOAT : NCHW");
  EXPECT_EQ(GetOpInfo(info, result), LX_QUERY_SUCC);
  EXPECT_EQ(result, "SupportInfo : support lxfusion");
  EXPECT_TRUE(GetOpSpecificInfo(info, result));
  EXPECT_EQ(result, "SpecificInfo : support lxfusion");
  functions->op_select_format = OpSelectTbeFormatV2StubFail;
  EXPECT_FALSE(SelectTbeOpFormat(info, result));
  EXPECT_EQ(registries.SetSpaceRegistry(saved), ge::GRAPH_SUCCESS);
}

// 连续轮询时，缺少必填任务 ID 的响应不能替换上一条已解析的预编译结果。
TEST(AscOpCompileST, malformed_completion_does_not_replace_previous_prebuild) {
  InitPyHandleStub();
  PythonAdapterManager adapter;
  ASSERT_TRUE(adapter.Initialize());
  auto &handles = HandleManager::Instance();
  handles.TE_PyList_Size = PyList_Size_1_Stub;
  std::vector<OpBuildTaskResultPtr> results;
  EXPECT_TRUE(adapter.GetFinishedCompilationTask(8, results));
  handles.TE_PyDict_GetItemString = [](PyObject *dict, const char *key) -> PyObject * {
    return std::string(key) == "task_id" ? nullptr : PyDict_GetItemString_Stub(dict, key);
  };
  EXPECT_FALSE(adapter.GetFinishedCompilationTask(8, results));
  InitPyHandleStub();
  EXPECT_TRUE(adapter.Finalize());
  EXPECT_TRUE(adapter.Finalize());
  ASSERT_EQ(results.size(), 1U);
  const auto &result = results.front();
  ASSERT_NE(result, nullptr);
  EXPECT_EQ(result->graphId, 8U);
  EXPECT_EQ(result->taskId, 8U);
  EXPECT_EQ(result->statusCode, 0);
  ASSERT_NE(result->preCompileRetPtr, nullptr);
  EXPECT_EQ(result->preCompileRetPtr->opPattern, "Opaque");
  EXPECT_EQ(result->preCompileRetPtr->coreType, "AiCore");
}

// Python 返回异常元组且没有 op_res 时，编译失败的任务仍需回传给对应图。
TEST(AscOpCompileST, failed_prebuild_returns_task_identity_and_python_diagnostic) {
  InitPyHandleStub();
  PythonAdapterManager adapter;
  ASSERT_TRUE(adapter.Initialize());
  auto &handles = HandleManager::Instance();
  handles.TE_PyDict_GetItemString = [](PyObject *dict, const char *key) -> PyObject * {
    if (std::string(key) == "op_res") {
      return nullptr;
    }
    auto *field = PyDict_GetItemString_Stub(dict, key);
    field->msg = key;
    field->res = field->msg == "except_msg" ? "invalid input shape" : "failed";
    return field;
  };
  handles._PyArg_Parse = ParseFailedTaskField;
  handles.TE_PyTuple_Size = PyTuple_Size_2_Stub;
  handles.TE_PyList_Size = PyList_Size_1_Stub;
  handles.TE_PyList_GetItem = [](PyObject *, Py_ssize_t) -> PyObject * {
    static PyObject key;
    key.msg = "errCode";
    return &key;
  };
  static bool readError;
  readError = false;
  handles.TE_PyDict_GetItem = [](PyObject *, PyObject *key) -> PyObject * {
    static PyObject value;
    value.msg = "E80001";
    readError = key->msg == "errCode";
    return &value;
  };
  std::vector<OpBuildTaskResultPtr> results;
  EXPECT_TRUE(adapter.GetFinishedCompilationTask(17, results));
  InitPyHandleStub();
  EXPECT_TRUE(adapter.Finalize());
  EXPECT_TRUE(readError);
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results.front()->graphId, 17U);
  EXPECT_EQ(results.front()->taskId, 23U);
  EXPECT_EQ(results.front()->statusCode, 1);
  EXPECT_EQ(results.front()->result, "failed");
  EXPECT_EQ(results.front()->pyExceptMsg, "invalid input shape");
  EXPECT_TRUE(results.front()->jsonFilePath.empty());
}

// 区分预编译与融合编译返回的数据，拒绝格式损坏和缺少必要字段的结果。
TEST(AscOpCompileST, compilation_result_requires_metadata_for_its_task_type) {
  std::string path;
  std::string pattern;
  std::string core;
  std::string info;
  std::string key;
  int check = -1;
  auto parse = [&](const char *data, int type) {
    return PythonAdapterManager::ParseResult(data, type, path, pattern, core, info, key, check);
  };
  EXPECT_FALSE(parse(nullptr, 0));
  EXPECT_FALSE(parse("{", 0));
  EXPECT_FALSE(parse(R"({"core_type":"AiCore"})", 0));
  EXPECT_TRUE(parse(R"({"pattern":"ElemWise"})", 0));
  EXPECT_EQ(pattern, "ElemWise");
  EXPECT_TRUE(core.empty());
  EXPECT_FALSE(parse(R"({"json_file_path":""})", 1));
  EXPECT_TRUE(parse(R"({"fusion_check_result":2})", 1));
  EXPECT_EQ(check, 2);
  EXPECT_TRUE(parse(R"({"json_file_path":"st_unbuilt.json","fusion_check_result":0})", 1));
  EXPECT_EQ(check, 0);
  EXPECT_EQ(path, "st_unbuilt.json");
}

TEST(AscOpCompileST, tbe_initialize_and_finalize) {
  InitPyHandleStub();
  TeConfigInfo::Instance().env_item_vec_[static_cast<size_t>(TeConfigInfo::EnvItem::TeParallelCompiler)] = "7";
  std::map<std::string, std::string> options;
  options.emplace(ge::SOC_VERSION, "Ascend910B1");
  bool isSupportParallel = false;
  EXPECT_EQ(TbeInitialize(options, &isSupportParallel), true);
  EXPECT_EQ(isSupportParallel, true);
  EXPECT_EQ(TbeFinalize(), true);
}
}  // namespace fusion
}  // namespace te
