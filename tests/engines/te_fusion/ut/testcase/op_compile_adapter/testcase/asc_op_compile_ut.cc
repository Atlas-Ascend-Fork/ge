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
#include "file_handle/te_file_handle.h"
#undef protected public
#undef private public

#include "ge_common/ge_common_api_types.h"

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
