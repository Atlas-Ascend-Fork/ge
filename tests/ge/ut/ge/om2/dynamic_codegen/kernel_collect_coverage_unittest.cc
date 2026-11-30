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
#include <numeric>
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/special_kernel_rules.h"
#include "common/om2/om2_kernel_binary_utils.h"
#include "engine/aicore/launch_kernel/ai_core_launch_kernel.h"
#include "framework/common/taskdown_common.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exe_graph/runtime/gert_tensor_data.h"
#include "exe_graph/runtime/runtime_tensor.h"
#include "graph/fast_graph/execute_graph.h"
#include "graph/op_kernel_bin.h"
#include "graph/utils/attr_utils.h"

namespace gert {
namespace om2 {
namespace {
using V = Om2ValueType;
using P = OutputCreatePolicy;
std::vector<uint32_t> ChainIndices(size_t count, uint32_t first) {
  std::vector<uint32_t> indices(count);
  std::iota(indices.begin(), indices.end(), first);
  return indices;
}

class Om2KernelCollectCoverageUT : public testing::Test {
 protected:
  ge::FastNode *Node(const char *type) {
    auto *node = graph_.AddNode(std::make_shared<ge::OpDesc>(type, type));
    if (node != nullptr) {
      (void)ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), kComputeNodeIndex, 0);
    }
    return node;
  }

 private:
  ge::ExecuteGraph graph_{"special_handlers"};
};

TEST_F(Om2KernelCollectCoverageUT, AicpuBinaryCodeEscapesJsonPathAndCachesLoadedHandle) {
  for (const auto *type : {"BuildCCArgsBinHandle", "BuildTfArgsBinHandle"}) {
    SCOPED_TRACE(type);
    auto *node = Node(type);
    ASSERT_NE(node, nullptr);
    const bool cc = std::string(type) == "BuildCCArgsBinHandle";
    const auto inputs = ChainIndices(cc ? 4U : 2U, 11U);
    const auto outputs = ChainIndices(cc ? 2U : 1U, 101U);
    std::vector<Chain> values(inputs.size()), output_values;
    values[0U].GetValue<ge::OpDesc *>() = node->GetOpDescBarePtr();
    char node_type[] = "Add";
    values[1U].GetValue<char *>() = node_type;
    const std::string path = "dir\\file\"\n\r\t.json";
    ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDescBarePtr(), "ops_json_path", path));
    auto builder = KernelCodeBuilderFactory::GetInstance().Create(type);
    ASSERT_NE(builder, nullptr);
    std::string code;
    EXPECT_NE(builder->GenerateKernelCode("LoadBinary", code), ge::GRAPH_SUCCESS);
    KernelCollectContext context(*node, inputs, outputs, values, output_values);
    KernelProgramInfo info;
    ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
    ASSERT_EQ(builder->GenerateKernelCode("LoadBinary", code), ge::GRAPH_SUCCESS);
    EXPECT_EQ(builder->GetImplType(), KernelImplType::kCodegenImpl);
    EXPECT_EQ(builder->GetRestoreConstInputIndices(), ChainIndices(inputs.size(), 0U));
    EXPECT_NE(code.find("aclError LoadBinary()"), std::string::npos);
    EXPECT_NE(code.find("chains_[101U]"), std::string::npos);
    EXPECT_NE(code.find("dir\\\\file\\\"\\n\\r\\t.json"), std::string::npos);
    EXPECT_NE(code.find("aicpu_bin_handles_.find(path)"), std::string::npos);
    EXPECT_NE(code.find("aclrtBinaryLoadFromFile(json_path, &options, &handle)"), std::string::npos);
    EXPECT_NE(code.find("output.Set(iter->second, nullptr)"), std::string::npos);
    EXPECT_EQ(info.output_policy, P::kGraphBound);
  }
}

TEST_F(Om2KernelCollectCoverageUT, ReleaseCustomBinaryUsesItsCollectedLeaseChain) {
  auto *node = Node("ReleaseCustAicpuBinHandle");
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("ReleaseCustAicpuBinHandle");
  ASSERT_NE(builder, nullptr);
  std::string code;
  EXPECT_NE(builder->GenerateKernelCode("ReleaseBinary", code), ge::GRAPH_SUCCESS);
  const std::vector<uint32_t> inputs{39U}, outputs;
  KernelCollectContext context(*node, inputs, outputs);
  KernelProgramInfo info;
  ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
  EXPECT_EQ(builder->GetImplType(), KernelImplType::kCodegenImpl);
  ASSERT_EQ(builder->GenerateKernelCode("ReleaseBinary", code), ge::GRAPH_SUCCESS);
  EXPECT_EQ(code, "  aclError ReleaseBinary() {\n    return ReleaseCustAicpuBin(chains_[39U]);\n  }\n");
}

TEST_F(Om2KernelCollectCoverageUT, CopyFlowCreatorsUseCollectedCountAndOutputChains) {
  struct Stage {
    const char *type;
    size_t input_count;
    size_t output_count;
    const char *code;
    P policy;
  };
  const std::vector<Stage> stages = {
      {"CalcCopyFlowAllocSizes", 10U, 1U, "InitCopyFlowSizesOutput(chains_[101U], 2U)", P::kCodegenImpl},
      {"PrepareCopyFlowResult", 12U, 2U, "InitCopyFlowTensorOutputs({&chains_[101U], &chains_[102U]})",
       P::kCodegenImpl},
      {"AllocCopyFlowHbm", 2U, 1U, "InitCopyFlowAllocOutput(chains_[101U], 2U)", P::kCodegenImpl}};
  for (const auto &stage : stages) {
    SCOPED_TRACE(stage.type);
    auto *node = Node(stage.type);
    ASSERT_NE(node, nullptr);
    auto builder = KernelCodeBuilderFactory::GetInstance().Create(stage.type);
    ASSERT_NE(builder, nullptr);
    auto inputs = ChainIndices(stage.input_count, 11U);
    const auto outputs = ChainIndices(stage.output_count, 101U);
    KernelCollectContext context(*node, inputs, outputs);
    KernelProgramInfo missing, info;
    EXPECT_NE(builder->Collect(context, missing), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "copy_flow_count", 2));
    ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
    EXPECT_EQ(info.output_policy, stage.policy);
    ASSERT_EQ(info.inputs.size(), stage.input_count);
    EXPECT_EQ(info.inputs.back().value_type,
              stage.input_count == 2U ? V::kTypedContinuousVectorSizeTPtr : V::kGeDataType);
    std::string code;
    if (stage.output_count == 0U) {
      EXPECT_NE(builder->GenerateOutputsCreatorCode(code), ge::GRAPH_SUCCESS);
    } else {
      ASSERT_EQ(builder->GenerateOutputsCreatorCode(code), ge::GRAPH_SUCCESS);
      EXPECT_EQ(code, stage.code);
    }
    inputs.pop_back();
    KernelProgramInfo malformed;
    EXPECT_NE(builder->Collect(context, malformed), ge::GRAPH_SUCCESS);
  }
}

TEST_F(Om2KernelCollectCoverageUT, GatherShapesCreatorUsesIntegerWidthAndHostPlacement) {
  for (const auto dtype : {ge::DT_INT32, ge::DT_INT64}) {
    auto *node = Node("GatherShapesKernel");
    ASSERT_NE(node, nullptr);
    node->GetOpDescBarePtr()->SetStreamId(9);
    ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "dtype", dtype));
    auto builder = KernelCodeBuilderFactory::GetInstance().Create("GatherShapesKernel");
    ASSERT_NE(builder, nullptr);
    const std::vector<uint32_t> inputs{11U, 12U}, outputs{101U};
    KernelCollectContext context(*node, inputs, outputs);
    std::string code;
    EXPECT_NE(builder->GenerateOutputsCreatorCode(code), ge::GRAPH_SUCCESS);
    KernelProgramInfo info;
    ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
    EXPECT_TRUE(info.require_compute_node_info);
    ASSERT_EQ(builder->GenerateOutputsCreatorCode(code), ge::GRAPH_SUCCESS);
    const size_t bytes = Shape::kMaxDimNum * (dtype == ge::DT_INT32 ? sizeof(int32_t) : sizeof(int64_t));
    EXPECT_EQ(code, "InitGatherShapesOutput(chains_[101U], " + std::to_string(bytes) + "U)");
    ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "dtype", ge::DT_FLOAT));
    KernelProgramInfo invalid;
    EXPECT_NE(builder->Collect(context, invalid), ge::GRAPH_SUCCESS);
  }
}

TEST_F(Om2KernelCollectCoverageUT, CustomAicpuBinaryCodeUsesContentKeyAndDedicatedLeaseSlot) {
  auto *node = Node("BuildCCArgsBinHandle");
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("BuildCCArgsBinHandle");
  ASSERT_NE(builder, nullptr);
  const std::vector<uint32_t> inputs{11U, 12U, 13U, 14U}, outputs{101U, 102U};
  std::vector<Chain> values(4U), output_values;
  values[0U].GetValue<ge::OpDesc *>() = node->GetOpDescBarePtr();
  char node_type[] = "CustomAdd";
  char so_name[] = "libcustom.so";
  values[1U].GetValue<char *>() = node_type;
  values[2U].GetValue<uint32_t>() = static_cast<uint32_t>(ge::ccKernelType::CUST_AI_CPU);
  values[3U].GetValue<char *>() = so_name;
  KernelCollectContext context(*node, inputs, outputs, values, output_values);
  KernelProgramInfo missing;
  EXPECT_NE(builder->Collect(context, missing), ge::GRAPH_SUCCESS);
  auto binary = std::make_shared<ge::OpKernelBin>(so_name, std::vector<char>{'E', 'L', 'F', '\0', 'X'});
  node->GetOpDescBarePtr()->SetExtAttr(ge::OP_EXTATTR_CUSTAICPU_KERNEL, binary);
  KernelProgramInfo info;
  ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
  std::string code;
  ASSERT_EQ(builder->GenerateKernelCode("LoadCustom", code), ge::GRAPH_SUCCESS);
  const auto key = GetKernelBinaryKey(binary->GetBinData(), binary->GetBinDataSize());
  EXPECT_EQ(code, "  aclError LoadCustom() {\n    return LoadCustAicpuBin(101U, 102U, \"" + key + "\");\n  }\n");
}

TEST_F(Om2KernelCollectCoverageUT, SessionBindingAndShapeSelectorKeepLoadAndRunContractsDistinct) {
  auto *node = Node("GetSessionId");
  ASSERT_NE(node, nullptr);
  auto builder = KernelCodeBuilderFactory::GetInstance().Create("GetSessionId");
  ASSERT_NE(builder, nullptr);
  const std::vector<uint32_t> inputs{11U}, outputs{101U};
  KernelCollectContext context(*node, inputs, outputs);
  KernelProgramInfo info;
  ASSERT_EQ(builder->Collect(context, info), ge::GRAPH_SUCCESS);
  EXPECT_EQ(builder->GetImplType(), KernelImplType::kEmptyImpl);
  EXPECT_TRUE(info.inputs.empty());
  EXPECT_TRUE(info.outputs.empty());
  ASSERT_EQ(info.chain_updates.size(), 1U);
  const auto &update = info.chain_updates.front();
  EXPECT_EQ(update.chain_index, 101U);
  EXPECT_EQ(update.source_kind, ChainSourceKind::kSessionId);
  EXPECT_EQ(update.binding_phase, ChainBindingPhase::kLoad);
  const auto *binding = FindSpecialFeedBinding("GetSessionId", 0U);
  ASSERT_NE(binding, nullptr);
  EXPECT_EQ(binding->kind, ChainBindingKind::kRtSession);
}

TEST_F(Om2KernelCollectCoverageUT, OrdinaryKernelsHaveNoBuiltinHandlerOrBuilder) {
  for (const auto *type : {"RankKernel", "CreateNotifies", "CopyFlowLaunch", "BuildTensor", "ExecuteCustomOp",
                           "DavinciModelCreate", "AicpuHostExecFunc", "LaunchKernelV2"}) {
    SCOPED_TRACE(type);
    EXPECT_EQ(KernelCodeBuilderFactory::GetInstance().Create(type), nullptr);
  }
}
}  // namespace
}  // namespace om2
}  // namespace gert
