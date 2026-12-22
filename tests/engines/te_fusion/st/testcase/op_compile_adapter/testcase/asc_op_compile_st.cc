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
