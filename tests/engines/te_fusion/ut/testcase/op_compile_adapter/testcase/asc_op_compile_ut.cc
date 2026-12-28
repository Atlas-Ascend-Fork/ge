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
#include <memory>
#include <string>
#include <vector>
#include <fstream>
#include <sys/stat.h>
#include <unistd.h>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "Python_stub.h"
#include "te_llt_utils.h"
#include "te_fusion_base.h"

#define private public
#define protected public
#include "tensor_engine/fusion_api.h"
#include "common/te_config_info.h"
#include "binary/binary_manager.h"
#include "binary/shape_generalization.h"
#include "python_adapter/python_adapter_manager.h"
#include "python_adapter/py_object_utils.h"
#include "file_handle/te_file_handle.h"
#undef protected public
#undef private public

#include "ge_common/ge_common_api_types.h"
#include "common_stub.h"
#include "binary/generate_simple_key.h"
#include "graph/compute_graph.h"
#include "graph/ge_context.h"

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
}  // namespace

// asc_op_compile 的 CheckIsFuzzyBuild 只依据 task 的 buildType，不再遍历节点查 TbeOpInfo
TEST(AscOpCompileUT, check_is_fuzzy_build_depends_only_on_build_type) {
  EXPECT_TRUE(BinaryManager::CheckIsFuzzyBuild(MakeFuzzyTask(FUZZILY_BUILD)));
  EXPECT_FALSE(BinaryManager::CheckIsFuzzyBuild(MakeFuzzyTask(INITIALLY_BUILD)));
  EXPECT_FALSE(BinaryManager::CheckIsFuzzyBuild(MakeFuzzyTask(ACCURATELY_BUILD)));
}

// 多节点（融合算子）场景：asc_op_compile 不支持融合泛化，直接返回 false
TEST(AscOpCompileUT, generalize_ops_rejects_fusion_nodes) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("add", "Add");
  ge::Node node1(opDesc, nullptr);
  ge::Node node2(opDesc, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {&node1, &node2};
  GeneralizedResult result;
  EXPECT_FALSE(ShapeGeneralization::GeneralizeOps(task, result));
}

// 融合算子的属性匹配被裁剪，MatchAttrs 对多节点直接返回 false
TEST(AscOpCompileUT, match_attrs_rejects_fusion_nodes) {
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
TEST(AscOpCompileUT, reuse_om_binary_rejects_fusion_nodes) {
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("add", "Add");
  ge::Node node1(opDesc, nullptr);
  ge::Node node2(opDesc, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes = {&node1, &node2};
  bool hasOmKeyId = false;
  EXPECT_FALSE(BinaryManager::Instance().ReuseOmBinaryCompileRes(task, hasOmKeyId));
}

// asc_op_compile 使用独立的 Python 模块，且不依赖 CannKB
TEST(AscOpCompileUT, initialize_imports_asc_op_compile_modules) {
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

TEST(AscOpCompileUT, tbe_initialize_and_finalize) {
  InitPyHandleStub();
  TeConfigInfo::Instance().env_item_vec_[static_cast<size_t>(TeConfigInfo::EnvItem::TeParallelCompiler)] = "7";
  std::map<std::string, std::string> options;
  options.emplace(ge::SOC_VERSION, "Ascend910B1");
  bool isSupportParallel = false;
  EXPECT_EQ(TbeInitialize(options, &isSupportParallel), true);
  EXPECT_EQ(isSupportParallel, true);
  EXPECT_EQ(TbeFinalize(), true);
}

TEST(AscOpCompileUT, tbe_finalize_with_npu_collect_path) {
  InitPyHandleStub();
  mkdir("/tmp/npu_collect_ut", 0700);
  TeConfigInfo &cfg = TeConfigInfo::Instance();
  const size_t envIndex = static_cast<size_t>(TeConfigInfo::EnvItem::NpuCollectPath);
  const std::string savedEnv = cfg.env_item_vec_[envIndex];
  cfg.env_item_vec_[envIndex] = "/tmp/npu_collect_ut";
  EXPECT_EQ(TbeFinalize(), true);
  cfg.env_item_vec_[envIndex] = savedEnv;
  rmdir("/tmp/npu_collect_ut");
}

class AscRegisteredOpUT : public testing::Test {
 protected:
  void SetUp() override {
    auto node = graph_->AddNode(std::make_shared<ge::OpDesc>("query", "QueryOp"));
    ASSERT_NE(node, nullptr);
    info_.SetNode(node);
    auto &registries = gert::DefaultOpImplSpaceRegistryV2::GetInstance();
    saved_ = registries.GetSpaceRegistry();
    auto registry = std::make_shared<gert::OpImplSpaceRegistryV2>();
    functions_ = registry->CreateOrGetOpImpl("QueryOp");
    ASSERT_NE(functions_, nullptr);
    ASSERT_EQ(registries.SetSpaceRegistry(registry), ge::GRAPH_SUCCESS);
  }

  void TearDown() override {
    gert::DefaultOpImplSpaceRegistryV2::GetInstance().SetSpaceRegistry(saved_);
  }

  ge::ComputeGraphPtr graph_ = std::make_shared<ge::ComputeGraph>("query_graph");
  TbeOpInfo info_{"query", "impl", "QueryOp", "AiCore"};
  std::shared_ptr<gert::OpImplSpaceRegistryV2> saved_;
  gert::OpImplKernelRegistry::OpImplFunctionsV2 *functions_ = nullptr;
};

TEST_F(AscRegisteredOpUT, capability_queries_return_registered_results) {
  functions_->check_support = CheckOpSupportedV2Stub;
  functions_->op_select_format = OpSelectTbeFormatV2Stub;
  functions_->get_op_support_info = OpGetSupportInfoV2Stub;
  functions_->get_op_specific_info = OpGetSpecificInfoV2Stub;
  CheckSupportedInfo supported;
  ASSERT_TRUE(CheckOpSupported(info_, supported));
  EXPECT_EQ(supported.isSupported, FULLY_SUPPORTED);
  EXPECT_TRUE(supported.dynamicCompileStatic);
  std::string result;
  EXPECT_TRUE(SelectTbeOpFormat(info_, result));
  EXPECT_EQ(result, "FLOAT : NCHW");
  EXPECT_EQ(GetOpInfo(info_, result), LX_QUERY_SUCC);
  EXPECT_EQ(result, "SupportInfo : support lxfusion");
  EXPECT_TRUE(GetOpSpecificInfo(info_, result));
  EXPECT_EQ(result, "SpecificInfo : support lxfusion");
}

TEST_F(AscRegisteredOpUT, custom_binary_key_uses_registered_generator) {
  GenerateSimpleKey generator("QueryOp", SimpleKeyModeType::CUSTOM_MODE, "default", "false", false);
  auto binary = std::make_shared<BinaryInfoBase>();
  binary->SetOppBinFlag(false);
  generator.SetBinaryInfoPtr(binary);
  generator.SetOpInfoPtr(std::make_shared<TbeOpInfo>(info_));
  std::string key;
  EXPECT_FALSE(generator.GenerateSimpleKeyStr(key));
  functions_->gen_simplifiedkey = [](gert::TilingContext *ctx, ge::char_t *result) -> ge::graphStatus {
    if (ctx == nullptr || result == nullptr) {
      return ge::GRAPH_FAILED;
    }
    result[0] = 'K';
    result[1] = '\0';
    return ge::GRAPH_SUCCESS;
  };
  key.clear();
  ASSERT_TRUE(generator.GenerateSimpleKeyStr(key));
  EXPECT_EQ(key, "K");
}

TEST_F(AscRegisteredOpUT, capability_queries_propagate_registered_failures) {
  functions_->check_support = CheckOpSupportedV2StubFail;
  functions_->op_select_format = OpSelectTbeFormatV2StubFail;
  functions_->get_op_support_info = OpGetSupportInfoV2StubFail;
  functions_->get_op_specific_info = OpGetSpecificInfoV2StubFail;
  CheckSupportedInfo supported;
  std::string result;
  EXPECT_FALSE(CheckOpSupported(info_, supported));
  EXPECT_FALSE(SelectTbeOpFormat(info_, result));
  EXPECT_EQ(GetOpInfo(info_, result), LX_QUERY_FAIL);
  EXPECT_FALSE(GetOpSpecificInfo(info_, result));
}

class AscPythonResultUT : public testing::Test {
 protected:
  void SetUp() override {
    InitPyHandleStub();
  }

  void TearDown() override {
    InitPyHandleStub();
  }
};

TEST_F(AscPythonResultUT, missing_python_module_fails_logger_initialization) {
  auto *saved = PyWrapper::PyPrintExceptionFunc;
  PyWrapper::PyPrintExceptionFunc = nullptr;
  HandleManager::Instance().TE_PyImport_ImportModule = PyImport_ImportModule_Stub_Return_None;
  EXPECT_FALSE(PyWrapper::InitPyLogger());
  PyWrapper::PyPrintExceptionFunc = saved;
}

TEST_F(AscPythonResultUT, missing_parallel_compiler_rejects_initialization) {
  PythonAdapterManager adapter;
  HandleManager::Instance().TE_PyImport_ImportModule = [](const char *name) -> PyObject * {
    return std::string(name) == "asc_op_compile.parallel_compilation" ? nullptr : PyImport_ImportModule_Stub(name);
  };
  EXPECT_FALSE(adapter.InitParallelCompilation());
}

TEST_F(AscPythonResultUT, options_reject_failed_allocation_and_insertion) {
  auto info = std::make_shared<TbeOpInfo>("relu", "impl", "Relu", "AiCore");
  auto &handles = HandleManager::Instance();
  auto newDict = handles.TE_PyDict_New;
  handles.TE_PyDict_New = []() -> PyObject * { return nullptr; };
  EXPECT_EQ(PyObjectUtils::GenPyOptionsInfo({info}), nullptr);
  EXPECT_EQ(PyObjectUtils::GenSuperKernelOptionsInfo({{"coreType", "AiCore"}}), nullptr);
  handles.TE_PyDict_New = newDict;
  handles.TE_PyDict_SetItemString = [](PyObject *, const char *, PyObject *) { return -1; };
  EXPECT_EQ(PyObjectUtils::GenPyOptionsInfo({info}), nullptr);
  EXPECT_EQ(PyObjectUtils::GenSuperKernelOptionsInfo({{"coreType", "AiCore"}}), nullptr);
  EXPECT_NE(PyObjectUtils::GenPyOptionsInfo({}), nullptr);
}

TEST_F(AscPythonResultUT, hardware_options_skip_empty_values_and_propagate_write_failure) {
  auto &hardware = TeConfigInfo::Instance().hardwareInfoMap_;
  const auto saved = hardware;
  hardware[ge::GetContext().SessionId()] = {{"empty_option", ""}, {"test_core_count", "4"}};
  HandleManager::Instance().TE_PyDict_SetItemString = [](PyObject *, const char *key, PyObject *) {
    EXPECT_STRNE(key, "empty_option");
    return std::string(key) == "test_core_count" ? -1 : 0;
  };
  EXPECT_EQ(PyObjectUtils::GenPyOptionDict(), nullptr);
  hardware = saved;
}

TEST_F(AscPythonResultUT, failed_dispatch_marks_task_failed) {
  PythonAdapterManager adapter;
  ASSERT_TRUE(adapter.Initialize());
  auto task = std::make_shared<OpBuildTask>();
  task->status = OP_TASK_STATUS::OP_TASK_PENDING;
  HandleManager::Instance().TE_PyObject_CallMethod_SizeT = PyObject_CallMethod_Stub_Return_None;
  EXPECT_FALSE(adapter.BuildOpAsync(task, "dispatch_prebuild_task", "s", "relu"));
  EXPECT_EQ(task->status, OP_TASK_STATUS::OP_TASK_FAIL);
  std::vector<OpBuildTaskResultPtr> results;
  EXPECT_FALSE(adapter.GetFinishedCompilationTask(1, results));
  EXPECT_TRUE(results.empty());
  InitPyHandleStub();
  EXPECT_TRUE(adapter.Finalize());
}

TEST_F(AscPythonResultUT, python_exception_preserves_op_name_and_error_code) {
  auto &handles = HandleManager::Instance();
  handles.TE_PyTuple_Size = PyTuple_Size_2_Stub;
  handles.TE_PyList_Size = PyList_Size_1_Stub;
  handles.TE_PyList_GetItem = [](PyObject *, Py_ssize_t) -> PyObject * {
    static PyObject key{};
    key.msg = "errCode";
    return &key;
  };
  handles.TE_PyDict_GetItem = [](PyObject *, PyObject *) -> PyObject * {
    static PyObject value{};
    value.msg = "E80001";
    return &value;
  };
  handles.TE_PyTuple_GetItem = [](PyObject *, Py_ssize_t index) -> PyObject * {
    static PyObject list{};
    static PyObject op{};
    op.msg = "relu";
    return index == 0 ? &list : &op;
  };
  PyObject tuple{};
  std::vector<std::map<std::string, std::string>> errors;
  PyWrapper::UploadPyException(&tuple, errors);
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors.front().at("op_name"), "relu");
  EXPECT_EQ(errors.front().at("errCode"), "E80001");
  PythonAdapterManager::PyErrMessageReport(&tuple);
  std::map<std::string, std::string> args;
  PyObjectPtr result;
  PyWrapper::UploadPyException(result, args);
  EXPECT_EQ(args.at("errCode"), "E80001");
  PyWrapper::PyErrMessageReport(result);
}

TEST_F(AscPythonResultUT, parse_string_list_appends_python_values) {
  HandleManager::Instance().TE_PyList_Size = PyList_Size_1_Stub;
  PyObjectPtr list(PyList_New(1), PyWrapper::PyObjectDecRef);
  std::vector<std::string> result = {"existing"};
  EXPECT_EQ(PyWrapper::PyParseStrList(list, result), 1);
  EXPECT_EQ(result, std::vector<std::string>({"existing", "op_unique_key"}));
}

TEST_F(AscPythonResultUT, malformed_exception_tuple_produces_no_diagnostics) {
  std::vector<std::map<std::string, std::string>> errors;
  PyWrapper::UploadPyException(nullptr, errors);
  PyObject tuple{};
  PyWrapper::UploadPyException(&tuple, errors);
  EXPECT_TRUE(errors.empty());
}

TEST_F(AscPythonResultUT, binary_digest_propagates_python_result_and_failure) {
  PythonAdapterManager adapter;
  ASSERT_TRUE(adapter.Initialize());
  auto &api = PythonApiCall::Instance();
  std::string value;
  EXPECT_TRUE(api.GetBinFileSha256Value(nullptr, 0, value));
  EXPECT_TRUE(value.empty());
  const char data[] = "kernel";
  EXPECT_TRUE(api.GetBinFileSha256Value(data, sizeof(data), value));
  EXPECT_EQ(value.size(), 64U);
  const auto original = value;
  HandleManager::Instance().TE_PyObject_CallMethod_SizeT = PyObject_CallMethod_Stub_Return_None;
  EXPECT_FALSE(api.GetBinFileSha256Value(data, sizeof(data), value));
  EXPECT_EQ(value, original);
  InitPyHandleStub();
  EXPECT_TRUE(adapter.Finalize());
}

TEST_F(AscPythonResultUT, failed_python_lookup_does_not_report_supported_function) {
  PythonAdapterManager adapter;
  ASSERT_TRUE(adapter.Initialize());
  auto &api = PythonApiCall::Instance();
  HandleManager::Instance().TE_PyObject_CallMethod_SizeT = PyObject_CallMethod_Stub_Return_None;
  EXPECT_FALSE(api.CheckFuncInPyModule("relu", "impl.relu"));
  std::string result;
  EXPECT_FALSE(api.GenerateStrSha256HashValue("relu", result));
  EXPECT_TRUE(api.GenerateStrSha256HashValue("", result));
  EXPECT_TRUE(result.empty());
  EXPECT_FALSE(api.DumpFusionJson("", ""));
  InitPyHandleStub();
  EXPECT_TRUE(adapter.Finalize());
}

TEST_F(AscPythonResultUT, missing_task_id_rejects_result) {
  PythonAdapterManager adapter;
  ASSERT_TRUE(adapter.Initialize());
  HandleManager::Instance().TE_PyList_Size = PyList_Size_1_Stub;
  HandleManager::Instance().TE_PyDict_GetItemString = [](PyObject *dict, const char *name) -> PyObject * {
    return std::string(name) == "task_id" ? nullptr : PyDict_GetItemString_Stub(dict, name);
  };
  PyObject result{};
  EXPECT_EQ(PythonAdapterManager::ParseOpTaskResult(&result), nullptr);
  std::vector<OpBuildTaskResultPtr> results;
  EXPECT_FALSE(adapter.GetFinishedCompilationTask(1, results));
  EXPECT_TRUE(results.empty());
  InitPyHandleStub();
  EXPECT_TRUE(adapter.Finalize());
}

TEST(AscOpCompileUT, tbe_finalize_session_info) {
  EXPECT_EQ(TbeFinalizeSessionInfo("test_session"), true);
}

TEST(AscOpCompileUT, get_kernel_meta_dir) {
  std::string dir = GetKernelMetaDir();
  EXPECT_FALSE(dir.empty());
}

TEST(AscOpCompileUT, shape_get_generalized_range) {
  std::vector<int64_t> currShape = {4, -1, 3};
  std::vector<std::pair<int64_t, int64_t>> shapeRange;
  ShapeGeneralization::GetGeneralizedRange(false, currShape, shapeRange);
  ASSERT_EQ(shapeRange.size(), 3U);
  EXPECT_EQ(shapeRange[0].first, 4);
  EXPECT_EQ(shapeRange[0].second, 4);
  EXPECT_EQ(shapeRange[1].first, 0);
  EXPECT_EQ(shapeRange[1].second, -1);
  EXPECT_EQ(shapeRange[2].first, 3);
  EXPECT_EQ(shapeRange[2].second, 3);

  std::vector<std::pair<int64_t, int64_t>> shapeRange2 = {{1, 5}};
  ShapeGeneralization::GetGeneralizedRange(true, currShape, shapeRange2);
  EXPECT_EQ(shapeRange2.size(), 1U);
  EXPECT_EQ(shapeRange2[0].first, 1);
  EXPECT_EQ(shapeRange2[0].second, 5);
}

TEST(AscOpCompileUT, shape_fill_value_null_desc_list) {
  NullDesc nullDesc;
  nullDesc.nullType = NullType::LIST_VALUE;
  nullDesc.nullDesc = {"nan", "inf", "-inf", "1.0"};
  nlohmann::json staticJson = nlohmann::json::object();
  nlohmann::json dynamicJson = nlohmann::json::object();
  bool hasNullDesc = false;
  ShapeGeneralization::FillValueNullDesc(nullDesc, staticJson, dynamicJson, hasNullDesc);
  EXPECT_TRUE(hasNullDesc);
  EXPECT_TRUE(staticJson.contains("value_null_desc"));
  EXPECT_TRUE(dynamicJson.contains("value_null_desc"));
}

TEST(AscOpCompileUT, shape_fill_value_null_desc_single) {
  NullDesc nullDesc;
  nullDesc.nullType = NullType::SINGLE_VALUE;
  nullDesc.nullDesc = {"nan"};
  nlohmann::json staticJson = nlohmann::json::object();
  nlohmann::json dynamicJson = nlohmann::json::object();
  bool hasNullDesc = false;
  ShapeGeneralization::FillValueNullDesc(nullDesc, staticJson, dynamicJson, hasNullDesc);
  EXPECT_TRUE(hasNullDesc);
  EXPECT_TRUE(staticJson.contains("value_null_desc"));

  NullDesc normalDesc;
  normalDesc.nullType = NullType::NORMAL;
  bool hasNullDesc2 = false;
  nlohmann::json staticJson2 = nlohmann::json::object();
  nlohmann::json dynamicJson2 = nlohmann::json::object();
  ShapeGeneralization::FillValueNullDesc(normalDesc, staticJson2, dynamicJson2, hasNullDesc2);
  EXPECT_FALSE(hasNullDesc2);
}

TEST(AscOpCompileUT, shape_get_attr_generalized_res) {
  nlohmann::json tensorJson = nlohmann::json::object();
  nlohmann::json binaryInfo;
  ShapeGeneralization::GetAttrGeneralizedResFromTensor(tensorJson, binaryInfo, false);
  EXPECT_FALSE(binaryInfo.contains("value"));

  nlohmann::json binaryInfo2;
  binaryInfo2["value"] = "old";
  binaryInfo2["dtype"] = "float";
  ShapeGeneralization::GetAttrGeneralizedResFromTensor(tensorJson, binaryInfo2, true);
  EXPECT_TRUE(binaryInfo2["value"].is_null());

  nlohmann::json binaryInfo3;
  binaryInfo3["value"] = "old";
  binaryInfo3["dtype"] = "int32";
  ShapeGeneralization::GetAttrGeneralizedResFromTensor(tensorJson, binaryInfo3, true);
  EXPECT_EQ(binaryInfo3["value"], tensorJson);

  nlohmann::json binaryInfo4;
  binaryInfo4["value"] = "old";
  binaryInfo4["dtype"] = 123;
  ShapeGeneralization::GetAttrGeneralizedResFromTensor(tensorJson, binaryInfo4, true);
  EXPECT_EQ(binaryInfo4["value"], "old");
}

TEST(AscOpCompileUT, opp_bin_flag) {
  BinaryInfoBase binaryInfo;
  EXPECT_FALSE(binaryInfo.GetOppBinFlag());
  binaryInfo.SetOppBinFlag(true);
  EXPECT_TRUE(binaryInfo.GetOppBinFlag());
}

TEST(AscOpCompileUT, read_op_binary_info_config_not_exist) {
  BinaryInfoBase binaryInfo;
  nlohmann::json config;
  EXPECT_FALSE(binaryInfo.ReadOpBinaryInfoConfig("/tmp/not_exist_binary_info.json", config));
}

TEST(AscOpCompileUT, read_op_binary_info_config_invalid_json) {
  std::ofstream ofs("/tmp/bad_binary_info.json");
  ofs << "{bad json}";
  ofs.close();
  BinaryInfoBase binaryInfo;
  nlohmann::json config;
  EXPECT_FALSE(binaryInfo.ReadOpBinaryInfoConfig("/tmp/bad_binary_info.json", config));
  std::remove("/tmp/bad_binary_info.json");
}

TEST(AscOpCompileUT, read_op_binary_info_config_valid) {
  std::ofstream ofs("/tmp/good_binary_info.json");
  ofs << "{\"Abs\":{}}";
  ofs.close();
  BinaryInfoBase binaryInfo;
  nlohmann::json config;
  EXPECT_TRUE(binaryInfo.ReadOpBinaryInfoConfig("/tmp/good_binary_info.json", config));
  EXPECT_TRUE(config.is_object());
  std::remove("/tmp/good_binary_info.json");
}

TEST(AscOpCompileUT, built_in_opp_latest_flag) {
  BinaryManager &mgr = BinaryManager::Instance();
  const bool saved = mgr.GetBuiltInOppLatestFlag();
  mgr.SetBuiltInOppLatestFlag(true);
  EXPECT_TRUE(mgr.GetBuiltInOppLatestFlag());
  mgr.SetBuiltInOppLatestFlag(false);
  EXPECT_FALSE(mgr.GetBuiltInOppLatestFlag());
  mgr.SetBuiltInOppLatestFlag(saved);
}

TEST(AscOpCompileUT, match_deterministic) {
  BinaryManager &mgr = BinaryManager::Instance();
  nlohmann::json opParams = {{"deterministic", "bad_value"}};
  nlohmann::json binJson = nlohmann::json::object();
  EXPECT_FALSE(mgr.MatchDeterministic(opParams, binJson));

  nlohmann::json opParams2 = {{"deterministic", "true"}};
  nlohmann::json binJson2 = {{"deterministic", "bad"}};
  EXPECT_FALSE(mgr.MatchDeterministic(opParams2, binJson2));

  nlohmann::json opParams3 = {{"deterministic", "ignore"}};
  nlohmann::json binJson3 = {{"deterministic", "false"}};
  EXPECT_TRUE(mgr.MatchDeterministic(opParams3, binJson3));
}

TEST(AscOpCompileUT, match_const_value) {
  nlohmann::json emptyJson = nlohmann::json::object();
  EXPECT_TRUE(BinaryManager::MatchConstValue(emptyJson));

  nlohmann::json withConstJson = {{"const_value", {{"const_value", 123}}}};
  EXPECT_FALSE(BinaryManager::MatchConstValue(withConstJson));
}

TEST(AscOpCompileUT, set_binary_reuse_attr) {
  BinaryManager &mgr = BinaryManager::Instance();
  const bool saved = mgr.GetBuiltInOppLatestFlag();
  mgr.SetBuiltInOppLatestFlag(true);
  ge::OpDescPtr opDesc = std::make_shared<ge::OpDesc>("node", "Abs");
  ge::AttrUtils::SetInt(opDesc, FE_IMPLY_TYPE, AICORE_IMPL_TYPE_NUM);
  ge::Node node(opDesc, nullptr);
  auto task = std::make_shared<OpBuildTask>();
  task->opNodes.push_back(&node);
  mgr.SetBinaryReuseAttr(task);
  int64_t oppPath = -1;
  ge::AttrUtils::GetInt(opDesc, OPP_PATH, oppPath);
  EXPECT_EQ(oppPath, OPP_LATEST_ENUM);
  mgr.SetBuiltInOppLatestFlag(saved);
}

TEST(AscOpCompileUT, match_single_op_attrs) {
  nlohmann::json empty = nlohmann::json::object();
  EXPECT_TRUE(BinaryManager::MatchSingleOpAttrs(empty, empty));

  nlohmann::json binWithAttrs = {{"attrs", nlohmann::json::array()}};
  EXPECT_FALSE(BinaryManager::MatchSingleOpAttrs(empty, binWithAttrs));

  nlohmann::json opWithAttrs = {{"attrs", nlohmann::json::array()}};
  nlohmann::json binNotArray = {{"attrs", nlohmann::json::object()}};
  EXPECT_FALSE(BinaryManager::MatchSingleOpAttrs(opWithAttrs, binNotArray));

  nlohmann::json opAttrs = {{"attrs", nlohmann::json::array({1})}};
  nlohmann::json binAttrs = {{"attrs", nlohmann::json::array({1, 2})}};
  EXPECT_FALSE(BinaryManager::MatchSingleOpAttrs(opAttrs, binAttrs));
}

TEST(AscOpCompileUT, get_json_value_by_json_file_path) {
  BinaryManager &mgr = BinaryManager::Instance();
  nlohmann::json jsonValue;
  EXPECT_FALSE(mgr.GetJsonValueByJsonFilePath("/tmp/not_exist_json_value.json", jsonValue));

  std::string badJson = "/tmp/bad_json_value.json";
  {
    std::ofstream ofs(badJson);
    ofs << "{bad}";
  }
  EXPECT_FALSE(mgr.GetJsonValueByJsonFilePath(badJson, jsonValue));
  std::remove(badJson.c_str());
}

TEST(AscOpCompileUT, get_high_performace_no_compile_info) {
  BinaryManager &mgr = BinaryManager::Instance();
  std::string noCompileInfo = "/tmp/no_compile_info.json";
  {
    std::ofstream ofs(noCompileInfo);
    ofs << "{\"op\":\"Abs\"}";
  }
  auto task = std::make_shared<OpBuildTask>();
  EXPECT_FALSE(mgr.GetHighPerformaceAndCompileInfoFromJson(task, noCompileInfo));
  std::remove(noCompileInfo.c_str());
}

TEST(AscOpCompileUT, shape_set_binary_const_value_none) {
  TbeOpTensor tensor("x", {3}, "float32", "ND");
  tensor.SetConstValueNone(true);
  tensor.SetConstValueRange(TbeAttrValue("x", 1.0f));
  nlohmann::json dynamicInfo = nlohmann::json::object();
  ShapeGeneralization::SetBinaryConstValue(tensor, dynamicInfo);
  EXPECT_TRUE(dynamicInfo.contains("const_value_range"));

  TbeOpTensor tensor2("x", {3}, "float32", "ND");
  tensor2.SetConstValueNone(true);
  nlohmann::json dynamicInfo2 = nlohmann::json::object();
  ShapeGeneralization::SetBinaryConstValue(tensor2, dynamicInfo2);
  EXPECT_FALSE(dynamicInfo2.contains("const_value_range"));
}

}  // namespace fusion
}  // namespace te
