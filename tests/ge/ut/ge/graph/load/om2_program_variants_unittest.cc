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
#include <memory>
#include <algorithm>
#include <set>
#include <vector>
#include "framework/common/helper/om2_package_helper.h"
#include "framework/common/gert_model_data_utils.h"
#include "common/om2/dynamic_codegen/execute_graph_dependencies.h"
#include "core/executor/multi_thread_topological/execution_data/free_launch_relation.h"
#include "common/bg_test.h"
#include "exe_graph/lowering/value_holder.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/attr_utils.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "lowering/execute_graph_preparer.h"
#include "lowering/model_converter.h"
#include "lowering/graph_converter.h"
#include <cstddef>
#include "stub/gert_runtime_stub.h"
#include "common/share_graph.h"
#include "faker/ge_model_builder.h"
#include "om2_package_test_utils.h"
#include "om2_compile_stub.h"
#include "register/kernel_registry.h"

namespace ge {
namespace {
uint32_t VariantEffect(gert::KernelContext *) {
  return GRAPH_SUCCESS;
}
REGISTER_KERNEL(Om2VariantEffect).RunFunc(VariantEffect);
void BuildExternalVariantGraph(std::shared_ptr<ExecuteGraph> &source) {
  source = std::make_shared<ExecuteGraph>("variants_external");
  ASSERT_TRUE(AttrUtils::SetListTensor(*source, gert::attr::kModelInputs, std::vector<GeTensor>{}));
  ASSERT_TRUE(AttrUtils::SetListTensor(*source, gert::attr::kModelOutputs, std::vector<GeTensor>{}));
  auto desc = std::make_shared<OpDesc>("effect", "Om2VariantEffect");
  ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kStage, "main"));
  GeTensorDesc output_desc(GeShape({2}), FORMAT_ND, DT_UINT8);
  output_desc.SetName("output");
  ASSERT_TRUE(AttrUtils::SetListTensor(*source, gert::attr::kModelOutputs, {GeTensor(output_desc)}));
  auto shell = std::make_shared<OpDesc>("output_shell", "OutputData");
  ASSERT_EQ(shell->AddOutputDesc(output_desc), GRAPH_SUCCESS);
  ASSERT_EQ(desc->AddInputDesc(output_desc), GRAPH_SUCCESS);
  auto *output_node = source->AddNode(shell);
  auto *node = source->AddNode(desc);
  ASSERT_NE(output_node, nullptr);
  ASSERT_NE(node, nullptr);
  ASSERT_NE(source->AddEdge(output_node, 0, node, 0), nullptr);
  ASSERT_EQ(ExecuteGraphUtils::SetGraphOutputs(source.get(), {{output_node, 0}}), GRAPH_SUCCESS);
}
void AddOriginalExternalOperations(const std::shared_ptr<ExecuteGraph> &source) {
  const char *names[] = {"copy_original", "launch_original", "free_original"};
  const char *types[] = {"CopyH2D", "ExecuteOpLaunch", "FreeMemory"};
  const size_t input_counts[] = {6U, 1U, 1U};
  std::vector<FastNode *> nodes;
  for (size_t i = 0U; i < 3U; ++i) {
    auto desc = std::make_shared<OpDesc>(names[i], types[i]);
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kStage, "main"));
    for (size_t port = 0U; port < input_counts[i]; ++port) {
      ASSERT_EQ(desc->AddInputDesc(GeTensorDesc()), GRAPH_SUCCESS);
    }
    if (i == 0U) {
      ASSERT_EQ(desc->AddOutputDesc(GeTensorDesc()), GRAPH_SUCCESS);
    }
    nodes.push_back(source->AddNode(desc));
    ASSERT_NE(nodes.back(), nullptr);
  }
  auto *output = source->GetDirectNode().front();
  for (int32_t port = 0; port < 6; ++port) {
    ASSERT_NE(source->AddEdge(output, 0, nodes[0U], port), nullptr);
  }
  ASSERT_NE(source->AddEdge(nodes[0U], 0, nodes[1U], 0), nullptr);
  ASSERT_NE(source->AddEdge(nodes[0U], 0, nodes[2U], 0), nullptr);
  ASSERT_NE(source->AddEdge(nodes[1U], kControlEdgeIndex, nodes[2U], kControlEdgeIndex), nullptr);
}

void ExpectPublishedViews(const gert::GertModelData &data, bool multithread) {
  ASSERT_EQ(data.models.size(), 1U);
  ASSERT_NE(data.models[0]->runtime, nullptr);
  EXPECT_GT(data.models[0]->runtime->so_artifact.data_size, 0U);
  std::string_view body;
  ASSERT_NO_FATAL_FAILURE(om2_test::GetGeneratedProgramBodySource(data, body));
  EXPECT_EQ(body.find("const Plan kMtPlan") != std::string_view::npos, multithread);
  std::string_view internal;
  ASSERT_NO_FATAL_FAILURE(om2_test::GetGeneratedSource(data, "runtime/om2_dyn_runtime_internal.h", internal));
  EXPECT_EQ(internal.find("#define OM2_RUNTIME_HAS_MT 1") != std::string_view::npos, multithread);
  EXPECT_NE(body.find("serial_view::ModelTables"), std::string_view::npos);
  EXPECT_EQ(body.find("mt_view::ModelTables") != std::string_view::npos, multithread);
}

using Om2ProgramVariantsUT = om2_test::DynamicPackageTest;
}  // namespace

// Frozen cross-library layouts from ee9fbbee5a. OM2 output travels through the new entry argument.
static_assert(sizeof(gert::GraphConverter) == sizeof(void *), "GraphConverter C++ ABI changed");
static_assert(offsetof(gert::ModelConverter::Args, stream_allocator) == 24U, "Args allocator offset changed");
static_assert(offsetof(gert::ModelConverter::Args, file_constant_mems) == 48U, "Args tail offset changed");
static_assert(sizeof(gert::ModelConverter::Args) == 56U, "Args C++ ABI changed");

TEST_F(Om2ProgramVariantsUT, ExternalViewsIgnoreCompileThreadCountAndPreserveCallerGraph) {
  gert::GertRuntimeStub runtime;
  for (const auto *n : {"1", "3", "invalid"}) {
    const om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", n);
    const om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
    auto source = std::make_shared<ExecuteGraph>("variants_external");
    ASSERT_TRUE(AttrUtils::SetListTensor(*source, gert::attr::kModelInputs, std::vector<GeTensor>{}));
    ASSERT_TRUE(AttrUtils::SetListTensor(*source, gert::attr::kModelOutputs, std::vector<GeTensor>{}));
    auto desc = std::make_shared<OpDesc>("effect", "Om2VariantEffect");
    ASSERT_TRUE(AttrUtils::SetStr(desc, gert::attr::kStage, "main"));
    GeTensorDesc output_desc(GeShape({2}), FORMAT_ND, DT_UINT8);
    output_desc.SetName("output");
    ASSERT_TRUE(AttrUtils::SetListTensor(*source, gert::attr::kModelOutputs, {GeTensor(output_desc)}));
    auto shell = std::make_shared<OpDesc>("output_shell", "OutputData");
    ASSERT_EQ(shell->AddOutputDesc(output_desc), GRAPH_SUCCESS);
    ASSERT_EQ(desc->AddInputDesc(output_desc), GRAPH_SUCCESS);
    auto *output_node = source->AddNode(shell);
    auto *node = source->AddNode(desc);
    ASSERT_NE(output_node, nullptr);
    ASSERT_NE(node, nullptr);
    ASSERT_NE(source->AddEdge(output_node, 0, node, 0), nullptr);
    ASSERT_EQ(ExecuteGraphUtils::SetGraphOutputs(source.get(), {{output_node, 0}}), GRAPH_SUCCESS);
    const auto graph = GraphUtilsEx::ExecuteGraph2Graph(source);
    ASSERT_NE(graph, nullptr);
    om2_test::Om2CompileStub compiler;
    gert::GertModelData data;
    ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*graph, data), SUCCESS);
    ASSERT_NO_FATAL_FAILURE(ExpectPublishedViews(data, true));
    EXPECT_EQ(source->GetDirectNodesSize(), 2U);
    EXPECT_TRUE(source->GetAllSubgraphs().empty());
    EXPECT_EQ(node->GetOpDescBarePtr(), desc.get());
    EXPECT_FALSE(desc->HasAttr(gert::kKernelExtendIndex));
    EXPECT_TRUE(data.kernels->binaries.empty());
  }
}

TEST_F(Om2ProgramVariantsUT, ExternalViewsKeepOriginalCopyAndLaunchFreeDependency) {
  gert::GertRuntimeStub runtime;
  const om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  std::shared_ptr<ExecuteGraph> source;
  ASSERT_NO_FATAL_FAILURE(BuildExternalVariantGraph(source));
  ASSERT_NO_FATAL_FAILURE(AddOriginalExternalOperations(source));
  const auto facade = GraphUtilsEx::ExecuteGraph2Graph(source);
  ASSERT_NE(facade, nullptr);
  om2_test::Om2CompileStub compiler;
  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
  ASSERT_NO_FATAL_FAILURE(ExpectPublishedViews(data, true));
  std::string_view planner;
  ASSERT_NO_FATAL_FAILURE(om2_test::GetGeneratedSource(data, "runtime/multithread/om2_dyn_planner.cc", planner));
  for (const auto *name : {"copy_original", "launch_original", "free_original"}) {
    EXPECT_NE(planner.find(name), std::string_view::npos);
  }
  EXPECT_NE(planner.find("CopyH2D"), std::string_view::npos);
  EXPECT_NE(planner.find("FreeMemory"), std::string_view::npos);
  EXPECT_EQ(source->GetDirectNodesSize(), 5U);
  EXPECT_TRUE(source->GetAllSubgraphs().empty());
}

TEST_F(Om2ProgramVariantsUT, GePublicBuildPublishesBothViewsAndSerializedResources) {
  gert::GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  const om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "invalid");
  const om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  auto graph = gert::ShareGraph::BuildRankGraph();
  ASSERT_EQ(graph->TopologicalSorting(), GRAPH_SUCCESS);
  const auto root = gert::GeModelBuilder(graph).BuildGeRootModel();
  ASSERT_NE(root, nullptr);
  om2_test::Om2CompileStub compiler;
  gert::GertModelData data;
  ASSERT_EQ(Om2PackageHelper().BuildDynamicGertModelData(root, data), SUCCESS);
  ASSERT_NO_FATAL_FAILURE(ExpectPublishedViews(data, true));
  std::string_view planner;
  ASSERT_NO_FATAL_FAILURE(om2_test::GetGeneratedSource(data, "runtime/multithread/om2_dyn_planner.cc", planner));
  EXPECT_NE(planner.find("GeneratedComputeNodeInfoDef"), std::string_view::npos);
  EXPECT_NE(data.models[0]->model_meta, nullptr);
  EXPECT_NE(data.kernels, nullptr);
  EXPECT_NE(data.online_prepare_data, nullptr);
}

TEST_F(Om2ProgramVariantsUT, ExternalVariantsRespectExactMultistreamEnvironment) {
  gert::GertRuntimeStub runtime;
  for (const auto *setting : {"0", "1", "01"}) {
    SCOPED_TRACE(setting);
    const om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", setting);
    std::shared_ptr<ExecuteGraph> source;
    ASSERT_NO_FATAL_FAILURE(BuildExternalVariantGraph(source));
    const auto facade = GraphUtilsEx::ExecuteGraph2Graph(source);
    ASSERT_NE(facade, nullptr);
    om2_test::Om2CompileStub compiler;
    gert::GertModelData data;
    ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
    ASSERT_NO_FATAL_FAILURE(ExpectPublishedViews(data, std::string(setting) != "1"));
    EXPECT_EQ(source->GetDirectNodesSize(), 2U);
    EXPECT_TRUE(source->GetAllSubgraphs().empty());
  }
}

TEST_F(Om2ProgramVariantsUT, ExternalVariantsRequireExactlyOneReusableAndNoAttachedStreams) {
  gert::GertRuntimeStub runtime;
  const om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  const std::pair<int, int> stream_counts[] = {{1, 0}, {2, 0}, {1, 1}};
  for (const auto &counts : stream_counts) {
    std::shared_ptr<ExecuteGraph> source;
    ASSERT_NO_FATAL_FAILURE(BuildExternalVariantGraph(source));
    ASSERT_TRUE(AttrUtils::SetInt(*source, gert::attr::kModelStreamCount, counts.first));
    ASSERT_TRUE(AttrUtils::SetInt(*source, gert::attr::kModelAttachedStreamCount, counts.second));
    const auto facade = GraphUtilsEx::ExecuteGraph2Graph(source);
    ASSERT_NE(facade, nullptr);
    om2_test::Om2CompileStub compiler;
    gert::GertModelData data;
    ASSERT_EQ(Om2PackageHelper().BuildGertModelDataFromGraph(*facade, data), SUCCESS);
    ASSERT_NO_FATAL_FAILURE(ExpectPublishedViews(data, counts == std::make_pair(1, 0)));
  }
}

class Om2VariantPassUT : public gert::bg::BgTestAutoCreateFrame {};
TEST_F(Om2VariantPassUT, OnlyMtCopyReceivesPassUpgradedHoldAddrAndOwnedRelations) {
  using gert::bg::ValueHolder;
  auto size = ValueHolder::CreateFeed(0);
  auto allocator = ValueHolder::CreateFeed(1);
  auto alloc = ValueHolder::CreateSingleDataOutput("AllocMemory", {size, allocator});
  auto launch = ValueHolder::CreateVoid<ValueHolder>("ExecuteOpLaunch", {ValueHolder::CreateFeed(2)});
  auto free = ValueHolder::CreateVoidGuarder("FreeMemory", alloc, {});
  ASSERT_TRUE(ValueHolder::AddDependency(launch, free).IsSuccess());
  auto frame = ValueHolder::PopGraphFrame();
  ASSERT_NE(frame, nullptr);
  const auto source = frame->GetExecuteGraph();
  const om2_test::ScopedEnvVar streams("ENABLE_DYNAMIC_SHAPE_MULTI_STREAM", "0");
  const om2_test::ScopedEnvVar threads("MAX_RUNTIME_CORE_NUMBER", "invalid");
  auto multithread = std::make_shared<ExecuteGraph>(source->GetName());
  ASSERT_EQ(ExecuteGraphUtils::CopyGraph(*source, *multithread), GRAPH_SUCCESS);
  ASSERT_EQ(gert::RunExecuteGraphPasses(*multithread, {}, {}, gert::ExecuteGraphPassGroup::kMultiThreadOnly),
            GRAPH_SUCCESS);
  EXPECT_EQ(free->GetFastNode()->GetType(), "FreeMemory");
  const auto *pairs = multithread->GetExtAttr<gert::FreeLaunchRelations>(gert::kFreeLaunchRelationsAttr);
  ASSERT_NE(pairs, nullptr);
  ASSERT_EQ(pairs->size(), 1U);
  for (const auto &pair : *pairs) {
    EXPECT_EQ(pair.first->GetType(), "FreeMemoryHoldAddr");
    EXPECT_TRUE(multithread->CheckNodeIsInGraph(pair.first));
    EXPECT_TRUE(multithread->CheckNodeIsInGraph(pair.second));
    EXPECT_NE(pair.first, free->GetFastNode());
  }
  ASSERT_EQ(gert::om2::RestoreLaunchFreeDependencies(*multithread), GRAPH_SUCCESS);
}
}  // namespace ge
