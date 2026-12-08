/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include <gtest/gtest.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include "mmpa/mmpa_api.h"
#include "aicpu_engine/engine/aicpu_engine.h"
#include "aicpu_engine/kernel_info/aicpu_cust_kernel_info.h"

#include "util/util.h"
#include "config/config_file.h"
#include "stub.h"

#include "ge/ge_api_types.h"
#include "ge/ge_error_codes.h"
#include "common/scope_guard.h"
#include "graph/op_kernel_bin.h"
#define private public
#include "cpu_engine/common/optimizer/cpu_optimizer.h"
#undef private

using namespace aicpu;
using namespace ge;
using namespace std;

TEST(AicpuKernelInfo, Initialize_SUCCESS) {
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(Initialize(options), SUCCESS);
  string kernelConfig;
  ASSERT_EQ(ConfigFile::GetInstance().GetValue("DNN_VM_AICPU_ASCENDOpsKernel", kernelConfig), true);
  ASSERT_EQ(kernelConfig, "CUSTAICPUKernel,AICPUKernel");
  string optimizerConfig;
  ASSERT_EQ(ConfigFile::GetInstance().GetValue("DNN_VM_AICPU_ASCENDGraphOptimizer", optimizerConfig), true);
  ASSERT_EQ(optimizerConfig, "AICPUOptimizer");
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);
  ASSERT_NE(opsKernelInfoStores["aicpu_ascend_kernel"], nullptr);
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->Initialize(options), SUCCESS);
}

TEST(AicpuKernelInfo, GetAllOpsKernelInfo_SUCCESS) {
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);
  map<string, OpInfo> infos;
  ASSERT_EQ(infos.size(), 0);
  opsKernelInfoStores["aicpu_ascend_kernel"]->GetAllOpsKernelInfo(infos);
  ASSERT_NE(infos.size(), 0);
}

TEST(AicpuKernelInfo, CheckSupported_SUCCESS) {
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);

  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  vector<int64_t> tensorShape = {1, 1, 3, 1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x", tensor1);
  opDescPtr->AddInputDesc("y", tensor1);
  opDescPtr->AddOutputDesc("z", tensor1);
  string unSupportedReason;
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->CheckSupported(opDescPtr, unSupportedReason), true);
  ASSERT_EQ(unSupportedReason, "");
}

TEST(AicpuKernelInfo, CheckSupportedTransData_SUCCESS) {
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);

  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_HWCN, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_Z, DT_INT32);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  AttrUtils::SetInt(opDescPtr, "groups", 16);
  string unSupportedReason;
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->CheckSupported(opDescPtr, unSupportedReason), true);
  ASSERT_EQ(unSupportedReason, "");
}

TEST(AicpuKernelInfo, CheckSupportedTransData_failed_group) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_HWCN, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_Z, DT_INT32);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  string unSupportedReason;
  const map<string, string> data_types;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_AICPU_ASCEND");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, CheckSupportedTransData_fail_01) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_ND, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_NZ_C0_16, DT_INT32);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  AttrUtils::SetInt(opDescPtr, "groups", 2);
  string unSupportedReason;
  const map<string, string> data_types;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_HOST_CPU");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, CheckSupportedTransData_fail_02) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_ND, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_NZ_C0_32, DT_INT32);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  AttrUtils::SetInt(opDescPtr, "groups", 2);
  string unSupportedReason;
  const map<string, string> data_types;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_HOST_CPU");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, CheckSupportedTransData_failed_group_num) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_HWCN, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_Z, DT_INT32);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  AttrUtils::SetInt(opDescPtr, "groups", 1);
  string unSupportedReason;
  const map<string, string> data_types;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_AICPU_ASCEND");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, CheckSupportedTransData_failed_type) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_HWCN, DT_FLOAT);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_Z, DT_FLOAT);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  const map<string, string> data_types = {{"input0", "DT_INT32"}, {"output0", "DT_INT32"}};
  AttrUtils::SetInt(opDescPtr, "groups", 16);
  string unSupportedReason;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_AICPU_ASCEND");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, CheckSupportedTransData_failed_output_type) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_HWCN, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_Z, DT_FLOAT);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  const map<string, string> data_types = {{"input0", "DT_INT32"}, {"output0", "DT_INT32"}};
  AttrUtils::SetInt(opDescPtr, "groups", 16);
  string unSupportedReason;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_AICPU_ASCEND");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, CheckSupportedTransData_failed_format) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_NHWC, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_Z, DT_INT32);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  AttrUtils::SetInt(opDescPtr, "groups", 16);
  string unSupportedReason;
  const map<string, string> data_types;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_AICPU_ASCEND");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, CheckSupportedTransData_failed_format_2) {
  OpDescPtr opDescPtr = make_shared<OpDesc>("TransData", "TransData");
  vector<int64_t> tensorShape1 = {1, 1, 4, 68};
  vector<int64_t> tensorShape2 = {10, 1, 16, 16};
  GeTensorDesc tensor1(GeShape(tensorShape1), FORMAT_FRACTAL_Z, DT_INT32);
  GeTensorDesc tensor2(GeShape(tensorShape2), FORMAT_FRACTAL_Z, DT_INT32);
  opDescPtr->AddInputDesc("src", tensor1);
  opDescPtr->AddOutputDesc("dst", tensor2);
  AttrUtils::SetInt(opDescPtr, "groups", 1);
  string unSupportedReason;
  const map<string, string> data_types;
  AicpuOpsKernelInfoStore aicpuOpsKernelInfoStore("DNN_VM_AICPU_ASCEND");
  ASSERT_EQ(aicpuOpsKernelInfoStore.CheckTransDataSupported(opDescPtr, data_types, unSupportedReason), false);
}

TEST(AicpuKernelInfo, opsFlagCheck_SUCCESS) {
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);

  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  vector<int64_t> tensorShape = {1, 1, 3, 1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x", tensor1);
  opDescPtr->AddInputDesc("y", tensor1);
  opDescPtr->AddOutputDesc("z", tensor1);
  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  string opsFlag;
  opsKernelInfoStores["aicpu_ascend_kernel"]->opsFlagCheck(*(graphPtr->AddNode(opDescPtr)), opsFlag);
  ASSERT_EQ(opsFlag, "");
}

TEST(AicpuKernelInfo, CompileOp_SUCCESS) {
  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);
  ASSERT_NE(opsKernelInfoStores["aicpu_ascend_kernel"], nullptr);
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->Initialize(options), SUCCESS);

  shared_ptr<ComputeGraph> graphPtr = make_shared<ComputeGraph>("test_graph");
  OpDescPtr opDescPtr = make_shared<OpDesc>("Add", "Add");
  auto nodePtr = graphPtr->AddNode(opDescPtr);
  vector<int64_t> tensorShape = {1, 1, 3, 1};
  GeTensorDesc tensor1(GeShape(tensorShape), FORMAT_NCHW, DT_INT32);
  opDescPtr->AddInputDesc("x1", tensor1);
  opDescPtr->AddInputDesc("x2", tensor1);
  opDescPtr->AddOutputDesc("y", tensor1);
  nodePtr->Init();

  std::vector<ge::NodePtr> nodeList;
  nodeList.push_back(nodePtr);
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->CompileOp(nodeList), SUCCESS);
  EXPECT_EQ(opDescPtr->TryGetExtAttr(OP_EXTATTR_CUSTAICPU_KERNEL, OpKernelBinPtr()), nullptr);
}

namespace {
class CustCompileInfo : public AicpuCustKernelInfo {
 public:
  void SetUserDefined(bool value) {
    infos_["TestBlock"].userDefined = value;
  }
  void SetKernelSo(const std::string &so) {
    infos_.at("TestBlock").kernelSo = so;
  }
};

class CustAicpuCompileUT : public testing::Test {
 protected:
  void SetUp() override {
    char original[MMPA_MAX_PATH] = {};
    had_custom_path = mmGetEnv("ASCEND_CUSTOM_OPP_PATH", original, sizeof(original)) == EN_OK;
    custom_path = original;
    char opp[MMPA_MAX_PATH] = {};
    had_opp_path = mmGetEnv("ASCEND_OPP_PATH", opp, sizeof(opp)) == EN_OK;
    opp_path = opp;
    char build_path[MMPA_MAX_PATH] = {};
    ASSERT_EQ(mmGetEnv("BUILD_PATH", build_path, sizeof(build_path)), EN_OK);
    ASSERT_EQ(setenv("ASCEND_OPP_PATH", (std::string(build_path) + "tests/engines/cpueng/stub/config").c_str(), 1), 0);
    vendor = std::string(build_path) + "tests/engines/cpueng/stub/config/vendors/test1";
    ASSERT_EQ(setenv("ASCEND_CUSTOM_OPP_PATH", vendor.c_str(), 1), 0);
    ASSERT_EQ(info.Initialize({}), SUCCESS);
    optimizer.cust_user_infos_["TestBlock"] = vendor;
    graph = std::make_shared<ComputeGraph>("custom_compile");
    static std::atomic<uint32_t> next_id{6705000U};
    graph_id = next_id.fetch_add(1U);
    ASSERT_TRUE(AttrUtils::SetInt(graph, kAttrNameRootGraphId, graph_id));
  }
  void TearDown() override {
    if (had_opp_path) {
      (void)setenv("ASCEND_OPP_PATH", opp_path.c_str(), 1);
    } else {
      (void)unsetenv("ASCEND_OPP_PATH");
    }
    if (had_custom_path) {
      (void)setenv("ASCEND_CUSTOM_OPP_PATH", custom_path.c_str(), 1);
    } else {
      (void)unsetenv("ASCEND_CUSTOM_OPP_PATH");
    }
  }
  NodePtr AddNode(const std::string &name) {
    auto op = std::make_shared<OpDesc>(name, "TestBlock");
    const GeTensorDesc tensor(GeShape({1}), FORMAT_NHWC, DT_INT32);
    op->AddInputDesc("x1", tensor);
    op->AddInputDesc("x2", tensor);
    op->AddOutputDesc("y", tensor);
    return graph->AddNode(op);
  }
  OpKernelBinPtr Binary(const NodePtr &node) {
    return node->GetOpDesc()->TryGetExtAttr(OP_EXTATTR_CUSTAICPU_KERNEL, OpKernelBinPtr());
  }
  void CheckMetadata(const NodePtr &node, const std::string &expected_so = "custom_so.ini") {
    std::string so;
    bool custom = false;
    EXPECT_TRUE(AttrUtils::GetStr(node->GetOpDesc(), "kernelSo", so));
    EXPECT_EQ(so, expected_so);
    EXPECT_TRUE(AttrUtils::GetBool(node->GetOpDesc(), kCustAicpuFlag, custom));
    EXPECT_TRUE(custom);
    ge::Buffer serialized;
    ASSERT_TRUE(AttrUtils::GetBytes(node->GetOpDesc(), kCustomizedOpDef, serialized));
    aicpuops::NodeDef node_def;
    ASSERT_TRUE(node_def.ParseFromArray(serialized.GetData(), serialized.GetSize()));
    ASSERT_NE(node_def.attrs().find(kCustAicpuFlag), node_def.attrs().end());
    EXPECT_TRUE(node_def.attrs().at(kCustAicpuFlag).b());
    ASSERT_NE(node_def.attrs().find("kernelSo"), node_def.attrs().end());
    EXPECT_EQ(node_def.attrs().at("kernelSo").s(), so);
    EXPECT_EQ(node_def.inputs_size(), 2);
    EXPECT_EQ(node_def.outputs_size(), 1);
  }
  std::map<std::string, OpFullInfo> Infos() {
    std::map<std::string, OpFullInfo> infos;
    EXPECT_EQ(info.GetOpInfos(infos), SUCCESS);
    return infos;
  }
  void CheckVersionedSoInBothOrders(const std::string &versioned_so) {
    for (const bool compile_first : {true, false}) {
      graph = std::make_shared<ComputeGraph>("versioned_so");
      ASSERT_TRUE(AttrUtils::SetInt(graph, kAttrNameRootGraphId, graph_id + (compile_first ? 2000000U : 3000000U)));
      auto node = AddNode("owner");
      const auto optimize = [&]() { return optimizer.OptimizeFusedGraph(*graph, Infos()); };
      ASSERT_EQ(compile_first ? info.CompileOp(node) : optimize(), SUCCESS);
      const auto binary = Binary(node);
      ASSERT_NE(binary, nullptr);
      EXPECT_EQ(std::string(reinterpret_cast<const char *>(binary->GetBinData()), binary->GetBinDataSize()),
                "versioned cpu so");
      CheckMetadata(node, versioned_so);

      auto peer = AddNode("consumer");
      ASSERT_EQ(compile_first ? optimize() : info.CompileOp(node), SUCCESS);
      ASSERT_EQ(info.CompileOp(peer), SUCCESS);
      EXPECT_EQ(Binary(node), binary);
      EXPECT_EQ(Binary(peer), nullptr);
      CheckMetadata(node, versioned_so);
      CheckMetadata(peer, versioned_so);
    }
  }
  CustCompileInfo info;
  CpuOptimizer optimizer;
  ComputeGraphPtr graph;
  uint32_t graph_id = 0U;
  bool had_custom_path = false;
  bool had_opp_path = false;
  std::string custom_path;
  std::string opp_path;
  std::string vendor;
};
}  // namespace

TEST_F(CustAicpuCompileUT, CompilePackagesBinaryAndRepeatedCompileKeepsOwner) {
  auto node = AddNode("owner");
  ASSERT_EQ(info.CompileOp(node), SUCCESS);
  const auto binary = Binary(node);
  ASSERT_NE(binary, nullptr);
  EXPECT_EQ(std::string(reinterpret_cast<const char *>(binary->GetBinData()), binary->GetBinDataSize()),
            "custom so info\n");
  ge::Buffer before;
  ASSERT_TRUE(AttrUtils::GetBytes(node->GetOpDesc(), kCustomizedOpDef, before));
  ASSERT_EQ(info.CompileOp(node), SUCCESS);
  EXPECT_EQ(Binary(node), binary);
  ge::Buffer after;
  ASSERT_TRUE(AttrUtils::GetBytes(node->GetOpDesc(), kCustomizedOpDef, after));
  EXPECT_EQ(std::string(reinterpret_cast<const char *>(before.GetData()), before.GetSize()),
            std::string(reinterpret_cast<const char *>(after.GetData()), after.GetSize()));
  CheckMetadata(node);
}

TEST_F(CustAicpuCompileUT, CompileThenOptimizePreservesBinaryAndFlags) {
  auto node = AddNode("compile_first");
  ASSERT_EQ(info.CompileOp(node), SUCCESS);
  const auto binary = Binary(node);
  ASSERT_NE(binary, nullptr);
  ASSERT_EQ(optimizer.OptimizeFusedGraph(*graph, Infos()), SUCCESS);
  EXPECT_EQ(Binary(node), binary);
  CheckMetadata(node);
}

TEST_F(CustAicpuCompileUT, OptimizeThenCompilePreservesBinaryAndFlags) {
  auto node = AddNode("optimize_first");
  ASSERT_EQ(optimizer.OptimizeFusedGraph(*graph, Infos()), SUCCESS);
  const auto binary = Binary(node);
  ASSERT_NE(binary, nullptr);
  ASSERT_EQ(info.CompileOp(node), SUCCESS);
  EXPECT_EQ(Binary(node), binary);
  CheckMetadata(node);
}

TEST_F(CustAicpuCompileUT, SharedSoHasOneOwnerAndEveryNodeIsCustom) {
  auto first = AddNode("first");
  auto second = AddNode("second");
  ASSERT_EQ(info.CompileOp(first), SUCCESS);
  ASSERT_EQ(info.CompileOp(second), SUCCESS);
  EXPECT_NE(Binary(first), nullptr);
  EXPECT_EQ(Binary(second), nullptr);
  CheckMetadata(first);
  CheckMetadata(second);
}

TEST_F(CustAicpuCompileUT, SameSoInDifferentGraphsHasIndependentOwners) {
  auto first = AddNode("first_graph");
  const auto first_graph = graph;
  ASSERT_EQ(info.CompileOp(first), SUCCESS);
  ASSERT_NE(Binary(first), nullptr);
  graph = std::make_shared<ComputeGraph>("second_graph");
  ASSERT_TRUE(AttrUtils::SetInt(graph, kAttrNameRootGraphId, graph_id + 1000000U));
  auto second = AddNode("second_graph");
  ASSERT_EQ(info.CompileOp(second), SUCCESS);
  ASSERT_NE(Binary(second), nullptr);
  EXPECT_NE(Binary(first), Binary(second));
  CheckMetadata(first);
  CheckMetadata(second);
}

TEST_F(CustAicpuCompileUT, NonUserDefinedCompileDoesNotPackage) {
  auto node = AddNode("not_user_defined");
  info.SetUserDefined(false);
  ASSERT_EQ(info.CompileOp(node), SUCCESS);
  EXPECT_EQ(Binary(node), nullptr);
  bool custom = true;
  ASSERT_TRUE(AttrUtils::GetBool(node->GetOpDesc(), kCustAicpuFlag, custom));
  EXPECT_FALSE(custom);
}

TEST_F(CustAicpuCompileUT, VersionedBuiltInSoUsesSamePolicyAndOwnerInBothOrders) {
  auto &config = ConfigFile::GetInstance();
  const auto config_file = std::filesystem::path(vendor).parent_path().parent_path() / "init.conf";
  ASSERT_EQ(config.LoadFile(config_file.string()).state, SUCCESS);
  std::string original_mode;
  ASSERT_TRUE(config.GetValue(kLoadCpuKernelsInModel, original_mode));
  GE_MAKE_GUARD(restore_mode, [&]() { config.SetValue(kLoadCpuKernelsInModel, original_mode); });
  char original_aicpu_path[MMPA_MAX_PATH] = {};
  const bool had_aicpu_path = mmGetEnv("ASCEND_AICPU_PATH", original_aicpu_path, sizeof(original_aicpu_path)) == EN_OK;
  char temp_dir[] = "/tmp/cust_aicpu_versioned_XXXXXX";
  ASSERT_NE(mkdtemp(temp_dir), nullptr);
  GE_MAKE_GUARD(restore_path, [&]() {
    if (had_aicpu_path) {
      (void)setenv("ASCEND_AICPU_PATH", original_aicpu_path, 1);
    } else {
      (void)unsetenv("ASCEND_AICPU_PATH");
    }
    std::error_code error;
    (void)std::filesystem::remove_all(temp_dir, error);
  });
  ASSERT_EQ(setenv("ASCEND_AICPU_PATH", temp_dir, 1), 0);
  const std::string versioned_so = "libpt_kernels_v1.0.1.so";
  const std::filesystem::path dir(optimizer.GetCpuKernelSoPath());
  ASSERT_TRUE(std::filesystem::create_directories(dir));
  {
    std::ofstream file(dir / versioned_so);
    ASSERT_TRUE(file << "versioned cpu so");
  }
  info.SetUserDefined(false);
  const std::string unversioned_so = "libpt_kernels.so";
  info.SetKernelSo(unversioned_so);

  std::string disabled = "0";
  config.SetValue(kLoadCpuKernelsInModel, disabled);
  auto unpackaged = AddNode("packaging_disabled");
  ASSERT_EQ(info.CompileOp(unpackaged), SUCCESS);
  EXPECT_EQ(Binary(unpackaged), nullptr);
  std::string so;
  ASSERT_TRUE(AttrUtils::GetStr(unpackaged->GetOpDesc(), "kernelSo", so));
  EXPECT_EQ(so, unversioned_so);

  std::string enabled = "1";
  config.SetValue(kLoadCpuKernelsInModel, enabled);
  optimizer.InitLoadCpuKernelsType();
  CheckVersionedSoInBothOrders(versioned_so);
}

TEST_F(CustAicpuCompileUT, MissingGraphIdStillPackagesBinary) {
  auto node = AddNode("no_graph_id");
  ASSERT_EQ(graph->DelAttr(kAttrNameRootGraphId), GRAPH_SUCCESS);
  ASSERT_EQ(info.CompileOp(node), SUCCESS);
  EXPECT_NE(Binary(node), nullptr);
  CheckMetadata(node);
}

TEST(AicpuKernelInfo, OppNewPath_001) {
  char *build_path = getenv("BUILD_PATH");
  std::string opp_path = std::string(build_path);
  setenv("ASCEND_OPP_PATH", opp_path.c_str(), 1);

  map<string, string> options;
  options[SOC_VERSION] = "Ascend910";
  ASSERT_EQ(Initialize(options), SUCCESS);
  string kernelConfig;
  ASSERT_EQ(ConfigFile::GetInstance().GetValue("DNN_VM_AICPU_ASCENDOpsKernel", kernelConfig), true);
  ASSERT_EQ(kernelConfig, "CUSTAICPUKernel,AICPUKernel");
  string optimizerConfig;
  ASSERT_EQ(ConfigFile::GetInstance().GetValue("DNN_VM_AICPU_ASCENDGraphOptimizer", optimizerConfig), true);
  ASSERT_EQ(optimizerConfig, "AICPUOptimizer");
  map<string, OpsKernelInfoStorePtr> opsKernelInfoStores;
  GetOpsKernelInfoStores(opsKernelInfoStores);
  ASSERT_NE(opsKernelInfoStores["aicpu_ascend_kernel"], nullptr);
  ASSERT_EQ(opsKernelInfoStores["aicpu_ascend_kernel"]->Initialize(options), SUCCESS);

  unsetenv("ASCEND_OPP_PATH");
}

TEST(AicpuCustKernelInfo, OppNewPath_002) {
  AicpuCustKernelInfo custKernelInfo;
  char *build_path = getenv("BUILD_PATH");
  std::string path = std::string(build_path) + "tests/engines/cpueng/stub/config/vendors";
  bool ret = custKernelInfo.GetCustJsonFile(path);
  ASSERT_EQ(ret, true);
}

TEST(AicpuCustKernelInfo, BuiltInCustGetJsonFile_SUCCESS) {
  AicpuCustKernelInfo custKernelInfo;
  char *build_path = getenv("BUILD_PATH");
  std::string path = std::string(build_path) + "tests/engines/cpueng/stub/config/";
  bool ret = custKernelInfo.GetBuiltInCustJsonFile(path);
  ASSERT_EQ(ret, true);
}

TEST(AicpuCustKernelInfo, ReadCustOpInfoFromJsonFile_SUCCESS) {
  char *build_path = getenv("BUILD_PATH");
  std::string path = "tests/engines/cpueng/stub/config/vendors/test1:tests/engines/cpueng/stub/config/vendors/test2";
  std::string opp_path = std::string(build_path) + path;
  AicpuCustKernelInfo custKernelInfo;
  bool ret = custKernelInfo.ReadCustOpInfoFromJsonFile(opp_path);
  ASSERT_EQ(ret, true);
}
