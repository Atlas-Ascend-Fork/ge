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

#include <set>
#include "common/om2/dynamic_codegen/info_collect/execution_order_collector.h"
#include "core/executor/sequential/execution_data/sequential_execution_data_builder.h"
#include "core/builder/equivalent_data_edges.h"
#include "common/ge_inner_attrs.h"
#include "common/om2/dynamic_codegen/info_collect/execution_plan_collector.h"
#include "common/om2/dynamic_codegen/info_collect/kernel_code_builder.h"
#include "common/om2/dynamic_codegen/info_collect/program_info_collector.h"
#include "common/om2/om2_online_prepare_data.h"
#include "common/om2/om2_kernel_binary_utils.h"
#include "framework/common/helper/om2_package_helper.h"
#include "framework/runtime/model_v2_executor.h"
#include "../../graph/load/om2_compile_stub.h"
#include "../../graph/load/om2_package_test_utils.h"
#include "common/share_graph.h"
#include "faker/ge_model_builder.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/fast_node_utils.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/op_desc_utils.h"
#include "graph/utils/op_desc_utils_ex.h"
#include "graph/op_kernel_bin.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "lowering/model_converter.h"
#include "stage/stage_splitter.h"
#include "stub/gert_runtime_stub.h"

namespace gert {
namespace om2 {
namespace {
void SetNodeDescs(const ge::NodePtr &node, const ge::GeTensorDesc &input, const ge::GeTensorDesc &output) {
  ASSERT_NE(node, nullptr);
  ASSERT_EQ(node->GetOpDesc()->UpdateInputDesc(0U, input), ge::GRAPH_SUCCESS);
  ASSERT_EQ(node->GetOpDesc()->UpdateOutputDesc(0U, output), ge::GRAPH_SUCCESS);
}

void MakeIfGraph(ge::ComputeGraphPtr &graph) {
  graph = ShareGraph::IfGraph();
  ASSERT_NE(graph, nullptr);
  const ge::GeTensorDesc condition(ge::GeShape(std::vector<int64_t>{}), ge::FORMAT_ND, ge::DT_BOOL);
  const ge::GeTensorDesc input(ge::GeShape({-1, -1}), ge::FORMAT_ND, ge::DT_FLOAT);
  const ge::GeTensorDesc output(ge::GeShape({-1}), ge::FORMAT_ND, ge::DT_INT64);
  ASSERT_NO_FATAL_FAILURE(SetNodeDescs(graph->FindNode("pred"), condition, condition));
  ASSERT_NO_FATAL_FAILURE(SetNodeDescs(graph->FindNode("input"), input, input));
  ASSERT_NO_FATAL_FAILURE(SetNodeDescs(graph->FindNode("if"), condition, output));
  ASSERT_EQ(graph->FindNode("if")->GetOpDesc()->UpdateInputDesc(1U, input), ge::GRAPH_SUCCESS);
  ASSERT_EQ(graph->FindNode("NetOutput")->GetOpDesc()->UpdateInputDesc(0U, output), ge::GRAPH_SUCCESS);
  for (const auto &name : {"then", "else"}) {
    auto branch = graph->GetSubgraph(name);
    ASSERT_NE(branch, nullptr);
    ASSERT_NO_FATAL_FAILURE(SetNodeDescs(branch->FindNode("data"), input, input));
    ASSERT_NO_FATAL_FAILURE(SetNodeDescs(branch->FindNode("shape"), input, output));
    auto desc = branch->FindNode("shape")->GetOpDesc();
    ge::OpDescUtilsEx::SetType(desc, "Shape");
    ASSERT_TRUE(ge::AttrUtils::SetInt(desc, "dtype", ge::DT_INT64));
    auto netoutput = branch->FindNode("NetOutput")->GetOpDesc();
    ASSERT_EQ(netoutput->UpdateInputDesc(0U, output), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(ge::AttrUtils::SetInt(netoutput->MutableInputDesc(0U), ge::ATTR_NAME_PARENT_NODE_INDEX, 0));
    ASSERT_EQ(branch->TopologicalSorting(), ge::GRAPH_SUCCESS);
  }
  ASSERT_EQ(graph->TopologicalSorting(), ge::GRAPH_SUCCESS);
}

void AppendSecondIf(const ge::ComputeGraphPtr &graph) {
  const auto first = graph->FindNode("if");
  auto desc = ge::OpDescUtils::CloneOpDesc(first->GetOpDesc());
  ASSERT_NE(desc, nullptr);
  desc->SetName("second_if");
  const auto input_desc = first->GetOpDesc()->GetOutputDesc(0U);
  ASSERT_EQ(desc->UpdateInputDesc(1U, input_desc), ge::GRAPH_SUCCESS);
  const auto second = graph->AddNode(desc);
  ASSERT_NE(second, nullptr);
  for (uint32_t i = 0U; i < 2U; ++i) {
    const auto &name = first->GetOpDesc()->GetSubgraphInstanceName(i);
    std::vector<ge::NodePtr> inputs;
    std::vector<ge::NodePtr> outputs;
    auto branch = ge::GraphUtils::CloneGraph(graph->GetSubgraph(name), "", inputs, outputs);
    ASSERT_NE(branch, nullptr);
    branch->SetName(name + "_second");
    branch->SetParentGraph(graph);
    branch->SetParentNode(second);
    ASSERT_NO_FATAL_FAILURE(SetNodeDescs(branch->FindNode("data"), input_desc, input_desc));
    auto shape = branch->FindNode("shape")->GetOpDesc();
    ASSERT_EQ(shape->UpdateInputDesc(0U, input_desc), ge::GRAPH_SUCCESS);
    ASSERT_EQ(desc->SetSubgraphInstanceName(i, branch->GetName()), ge::GRAPH_SUCCESS);
    ASSERT_EQ(graph->AddSubgraph(branch), ge::GRAPH_SUCCESS);
  }
  ASSERT_EQ(ge::GraphUtils::AddEdge(graph->FindNode("pred")->GetOutDataAnchor(0), second->GetInDataAnchor(0)),
            ge::GRAPH_SUCCESS);
  ASSERT_EQ(ge::GraphUtils::AddEdge(first->GetOutDataAnchor(0), second->GetInDataAnchor(1)), ge::GRAPH_SUCCESS);
  const auto output = graph->FindNode("NetOutput");
  ASSERT_EQ(ge::GraphUtils::RemoveEdge(first->GetOutDataAnchor(0), output->GetInDataAnchor(0)), ge::GRAPH_SUCCESS);
  ASSERT_EQ(ge::GraphUtils::AddEdge(second->GetOutDataAnchor(0), output->GetInDataAnchor(0)), ge::GRAPH_SUCCESS);
  output->GetOpDesc()->SetSrcName({"second_if"});
  ASSERT_EQ(graph->TopologicalSorting(), ge::GRAPH_SUCCESS);
}

struct LoweredIf {
  ge::GeRootModelPtr model;
  ge::ExecuteGraphPtr graph;
  ge::ExecuteGraph *main = nullptr;
  ChainNormalizer normalizer;
  std::vector<ChainInfo> chains;

  void Build(bool chained = false) {
    ge::ComputeGraphPtr compute;
    ASSERT_NO_FATAL_FAILURE(MakeIfGraph(compute));
    if (chained) {
      ASSERT_NO_FATAL_FAILURE(AppendSecondIf(compute));
    }
    model = GeModelBuilder(compute).BuildGeRootModel();
    ASSERT_NE(model, nullptr);
    ModelConverter::Args args;
    args.for_om2 = true;
    graph = ModelConverter().ConvertGeModelToExecuteGraph(model, args);
    ASSERT_NE(graph, nullptr);
    auto *main_node = ge::ExecuteGraphUtils::FindFirstNodeMatchType(graph.get(), "Main");
    ASSERT_NE(main_node, nullptr);
    main = ge::FastNodeUtils::GetSubgraphFromNode(main_node, 0U);
    ASSERT_NE(main, nullptr);
    ASSERT_EQ(normalizer.Normalize(*graph, chains), ge::GRAPH_SUCCESS);
  }
};

void CheckBranchRegions(const ProgramBlock &block) {
  ASSERT_LT(block.root_region_index, block.regions.size());
  const ProgramStep *conditional = nullptr;
  for (const auto &step : block.regions[block.root_region_index].steps) {
    if (step.kind == ProgramStepKind::kIf) {
      ASSERT_EQ(conditional, nullptr);
      conditional = &step;
    }
  }
  ASSERT_NE(conditional, nullptr);
  ASSERT_LT(conditional->condition_region_index, block.regions.size());
  const auto &info = conditional->if_info;
  EXPECT_EQ(info.selector_value_type, Om2ValueType::kUInt32T);
  ASSERT_EQ(info.branches.size(), 2U);
  EXPECT_NE(info.branches[0].region_index, info.branches[1].region_index);
  for (size_t i = 0; i < info.branches.size(); ++i) {
    const auto &branch = info.branches[i];
    EXPECT_EQ(branch.selector_value, i);
    ASSERT_LT(branch.region_index, block.regions.size());
    EXPECT_FALSE(block.regions[branch.region_index].steps.empty());
  }
}

TEST(ExecutionPlanCoverageUT, CollectsLoweredIfRegionsForBothTopologicalPolicies) {
  GertRuntimeStub stub;
  LoweredIf lowered;
  ASSERT_NO_FATAL_FAILURE(lowered.Build());
  for (const auto policy : {ProgramPlanType::kStructuredTopological, ProgramPlanType::kStructuredTopologicalPriority}) {
    ProgramBlock block;
    ASSERT_EQ(ExecutionPlanCollector().Collect(*lowered.main, lowered.normalizer, policy, block), ge::GRAPH_SUCCESS);
    EXPECT_EQ(block.plan_type, policy);
    ASSERT_NO_FATAL_FAILURE(CheckBranchRegions(block));
    for (const auto &dependency : block.kernel_dependencies) {
      EXPECT_LT(dependency.predecessor, block.kernels.size());
      EXPECT_LT(dependency.successor, block.kernels.size());
      EXPECT_NE(dependency.predecessor, dependency.successor);
    }
  }
  ProgramInfo collected;
  ASSERT_EQ(ProgramInfoCollector().Collect(*lowered.graph, collected), ge::GRAPH_SUCCESS);
  EXPECT_FALSE(collected.chains.empty());
  EXPECT_FALSE(collected.resources.model_desc.empty());
}

uint32_t FindKernelStep(const ProgramBlock &block, const ProgramRegion &region, const char *name) {
  for (uint32_t index = 0U; index < region.steps.size(); ++index) {
    const auto &step = region.steps[index];
    if (step.kind == ProgramStepKind::kKernel && block.kernels[step.kernel_index].execution_node_name == name) {
      return index;
    }
  }
  return kInvalidProgramIndex;
}

void CheckExplicitIfControlEdges(LoweredIf &lowered, ge::FastNode *first, ge::FastNode *second) {
  const auto add_control = [&](ge::FastNode *src, ge::FastNode *dst) {
    return lowered.main->AddEdge(src, ge::kControlEdgeIndex, dst, ge::kControlEdgeIndex);
  };
  for (bool add_if_control : {false, true}) {
    SCOPED_TRACE(add_if_control);
    if (add_if_control) {
      ASSERT_NE(add_control(first, second), nullptr);
    }
    ProgramBlock block;
    ASSERT_EQ(ExecutionPlanCollector().Collect(*lowered.main, lowered.normalizer,
                                               ProgramPlanType::kStructuredTopological, block),
              ge::GRAPH_SUCCESS);
    const auto &region = block.regions[block.root_region_index];
    std::vector<uint32_t> if_steps;
    for (uint32_t index = 0U; index < region.steps.size(); ++index) {
      if (region.steps[index].kind == ProgramStepKind::kIf) {
        if_steps.push_back(index);
      }
    }
    ASSERT_EQ(if_steps.size(), 2U);
    // The fixture's real first -> second data edge fixes the If step order, even with equal selectors.
    const auto before = FindKernelStep(block, region, "before_if");
    const auto after = FindKernelStep(block, region, "after_if");
    ASSERT_NE(before, kInvalidProgramIndex);
    ASSERT_NE(after, kInvalidProgramIndex);
    std::set<std::pair<uint32_t, uint32_t>> if_edges;
    for (const auto &edge : region.step_control_dependencies) {
      ASSERT_LT(edge.predecessor_step, region.steps.size());
      ASSERT_LT(edge.successor_step, region.steps.size());
      if (region.steps[edge.predecessor_step].kind == ProgramStepKind::kIf ||
          region.steps[edge.successor_step].kind == ProgramStepKind::kIf) {
        EXPECT_TRUE(if_edges.emplace(edge.predecessor_step, edge.successor_step).second);
      }
    }
    std::set<std::pair<uint32_t, uint32_t>> expected = {{before, if_steps[0U]}, {if_steps[1U], after}};
    if (add_if_control) {
      expected.emplace(if_steps[0U], if_steps[1U]);
    }
    EXPECT_EQ(if_edges, expected);
  }
}

TEST(ExecutionPlanCoverageUT, CollectsOnlyExplicitControlEdgesAcrossIfSteps) {
  GertRuntimeStub stub;
  LoweredIf lowered;
  ASSERT_NO_FATAL_FAILURE(lowered.Build(true));
  std::vector<ge::FastNode *> if_nodes;
  for (auto *node : lowered.main->GetDirectNode()) {
    if (node->GetType() == "If") {
      if_nodes.push_back(node);
    }
  }
  ASSERT_EQ(if_nodes.size(), 2U);
  auto *first = if_nodes[0U];
  auto *second = if_nodes[1U];
  ASSERT_NE(second->GetInDataEdgeByIndex(1), nullptr);
  ASSERT_EQ(second->GetInDataEdgeByIndex(1)->src, first);
  // Lowering supplies its own ordering and release edges. Keep the data path
  // and replace the If control edges so this fixture owns its exact edge set.
  std::set<const ge::FastEdge *> lowered_controls;
  for (auto *if_node : if_nodes) {
    const auto &incoming = if_node->GetAllInControlEdgesRef();
    const auto &outgoing = if_node->GetAllOutControlEdgesRef();
    lowered_controls.insert(incoming.cbegin(), incoming.cend());
    lowered_controls.insert(outgoing.cbegin(), outgoing.cend());
  }
  for (const auto *edge : lowered_controls) {
    if (edge != nullptr) {
      ASSERT_EQ(lowered.main->RemoveEdge(edge), ge::GRAPH_SUCCESS);
    }
  }
  auto *before = lowered.main->AddNode(std::make_shared<ge::OpDesc>("before_if", "NoOp"));
  auto *after = lowered.main->AddNode(std::make_shared<ge::OpDesc>("after_if", "NoOp"));
  ASSERT_NE(before, nullptr);
  ASSERT_NE(after, nullptr);
  const auto add_control = [&](ge::FastNode *src, ge::FastNode *dst) {
    return lowered.main->AddEdge(src, ge::kControlEdgeIndex, dst, ge::kControlEdgeIndex);
  };
  ASSERT_NE(add_control(before, first), nullptr);
  ASSERT_NE(add_control(before, first), nullptr);
  ASSERT_NE(add_control(second, after), nullptr);

  ASSERT_NO_FATAL_FAILURE(CheckExplicitIfControlEdges(lowered, first, second));
}

TEST(ExecutionPlanCoverageUT, MarksInnerDataControlEdgesInConditionAndBranchRegions) {
  for (uint32_t subgraph_index : {0U, 1U}) {
    SCOPED_TRACE(subgraph_index);
    GertRuntimeStub stub;
    LoweredIf lowered;
    ASSERT_NO_FATAL_FAILURE(lowered.Build());
    auto *if_node = ge::ExecuteGraphUtils::FindFirstNodeMatchType(lowered.main, "If");
    ASSERT_NE(if_node, nullptr);
    auto *subgraph = ge::FastNodeUtils::GetSubgraphFromNode(if_node, subgraph_index);
    ASSERT_NE(subgraph, nullptr);
    auto *inner_data = ge::ExecuteGraphUtils::FindFirstNodeMatchType(subgraph, "InnerData");
    ASSERT_NE(inner_data, nullptr);
    for (bool add_control : {false, true}) {
      if (add_control) {
        auto *consumer = subgraph->AddNode(std::make_shared<ge::OpDesc>("inner_data_guarded_kernel", "NoOp"));
        ASSERT_NE(consumer, nullptr);
        ASSERT_NE(subgraph->AddEdge(inner_data, ge::kControlEdgeIndex, consumer, ge::kControlEdgeIndex), nullptr);
      }
      ProgramBlock block;
      ASSERT_EQ(ExecutionPlanCollector().Collect(*lowered.main, lowered.normalizer,
                                                 ProgramPlanType::kStructuredTopological, block),
                ge::GRAPH_SUCCESS);
      size_t conditionals = 0U;
      for (const auto &step : block.regions[block.root_region_index].steps) {
        if (step.kind == ProgramStepKind::kIf) {
          ++conditionals;
          EXPECT_EQ(step.if_info.has_inner_data_control_edges, add_control);
        }
      }
      EXPECT_EQ(conditionals, 1U);
    }
  }
}

TEST(ExecutionPlanCoverageUT, RejectsBrokenControlSkeletonAndUnsupportedPolicies) {
  struct InvalidControl {
    const char *type;
    const char *replacement;
    const char *diagnostic;
  };
  const InvalidControl cases[]{{"SwitchNotify", "NoOp", "switch_notify"},
                               {"WaitAnyone", "NoOp", "wait_anyone"},
                               {"BranchPivot", "BranchPivot", "invalid branch"}};
  for (const auto &item : cases) {
    SCOPED_TRACE(item.type);
    GertRuntimeStub stub;
    LoweredIf lowered;
    ASSERT_NO_FATAL_FAILURE(lowered.Build());
    auto *if_node = ge::ExecuteGraphUtils::FindFirstNodeMatchType(lowered.main, "If");
    ASSERT_NE(if_node, nullptr);
    auto *condition_graph = ge::FastNodeUtils::GetSubgraphFromNode(if_node, 0U);
    ASSERT_NE(condition_graph, nullptr);
    auto *node = ge::ExecuteGraphUtils::FindFirstNodeMatchType(condition_graph, item.type);
    ASSERT_NE(node, nullptr);
    node->GetOpDescBarePtr()->SetType(item.replacement);
    ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), ge::kRelativeBranch, 0));
    ProgramBlock block;
    stub.GetSlogStub().Clear();
    EXPECT_NE(ExecutionPlanCollector().Collect(*lowered.main, lowered.normalizer,
                                               ProgramPlanType::kStructuredTopological, block),
              ge::GRAPH_SUCCESS);
    EXPECT_NE(stub.GetSlogStub().FindLog(DLOG_ERROR, item.diagnostic), -1);
  }
  GertRuntimeStub stub;
  LoweredIf lowered;
  ASSERT_NO_FATAL_FAILURE(lowered.Build());
  for (const auto policy : {ProgramPlanType::kSequential, static_cast<ProgramPlanType>(99)}) {
    ProgramBlock block;
    EXPECT_NE(ExecutionPlanCollector().Collect(*lowered.main, lowered.normalizer, policy, block), ge::GRAPH_SUCCESS);
  }
}

using ExecutionPlanPackageUT = ge::om2_test::DynamicPackageTest;

TEST_F(ExecutionPlanPackageUT, PackagesLoweredIfAndRetainsOnlinePreparationGraphs) {
  GertRuntimeStub stub;
  ge::ComputeGraphPtr graph;
  ASSERT_NO_FATAL_FAILURE(MakeIfGraph(graph));
  graph->SetGraphID(37U);
  auto model = GeModelBuilder(graph).BuildGeRootModel();
  ASSERT_NE(model, nullptr);
  ge::om2_test::Om2CompileStub compile;
  GertModelData data;
  ASSERT_EQ(ge::Om2PackageHelper().BuildDynamicGertModelData(model, data), ge::SUCCESS);
  ASSERT_NE(data.online_prepare_data, nullptr);
  EXPECT_EQ(data.online_prepare_data->graph_id, 37U);
  EXPECT_TRUE(data.online_prepare_data->prepare_ge_variables);
  ASSERT_FALSE(data.online_prepare_data->graphs.empty());
  EXPECT_EQ(data.online_prepare_data->graphs.front(), graph);
  ASSERT_EQ(data.models.size(), 1U);
  ASSERT_NE(data.models[0], nullptr);
  EXPECT_EQ(data.models[0]->execution_type, GertModelExecutionType::kDynamic);
}

class MaterializedRestoreBuilder final : public KernelCodeBuilder {
 public:
  std::vector<uint32_t> GetRestoreConstInputIndices() const override {
    return {0U};
  }
  KernelImplType GetImplType() const override {
    return KernelImplType::kCodegenImpl;
  }
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    if (context.input_chains[0U].GetValue<uint64_t>() != 17U) {
      return ge::GRAPH_FAILED;
    }
    info.execution_node_name = context.node.GetNamePtr();
    info.kernel_type = context.node.GetTypePtr();
    info.inputs = {{context.input_chain_indices[0U], Om2ValueType::kUInt64T},
                   {context.input_chain_indices[1U], Om2ValueType::kUInt64T}};
    return ge::GRAPH_SUCCESS;
  }
};
REGISTER_KERNEL_CODE_BUILDER("Om2MaterializedRestoreUT", MaterializedRestoreBuilder);

struct MaterializedRestoreGraph {
  ge::ExecuteGraph graph{"restore_graph"};
  ge::FastNode *consumer = nullptr;
  ge::ExecuteGraph *main = nullptr;
  ChainNormalizer normalizer;
  std::vector<ChainInfo> chains;

  void Build() {
    auto desc = std::make_shared<ge::OpDesc>("restore_consumer", "Om2MaterializedRestoreUT");
    ASSERT_EQ(desc->AddInputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
    ASSERT_EQ(desc->AddInputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(ge::AttrUtils::SetStr(desc, attr::kStage, attr::kStageMain));
    consumer = graph.AddNode(desc);
    ASSERT_NE(consumer, nullptr);
    ASSERT_NO_FATAL_FAILURE(AddConstant(0U, 17U));
    ASSERT_NO_FATAL_FAILURE(AddConstant(1U, 29U));
    ge::StagePlan plan;
    ASSERT_EQ(ge::StageAnalyzer(graph).Analyze(plan), ge::GRAPH_SUCCESS);
    ASSERT_EQ(ge::StageSplitter(graph).Split(plan, {}), ge::GRAPH_SUCCESS);
    ASSERT_EQ(graph.TopologicalSorting(), ge::GRAPH_SUCCESS);
    ASSERT_EQ(normalizer.Normalize(graph, chains), ge::GRAPH_SUCCESS);
    auto *main_node = ge::ExecuteGraphUtils::FindFirstNodeMatchType(&graph, "Main");
    ASSERT_NE(main_node, nullptr);
    main = ge::FastNodeUtils::GetSubgraphFromNode(main_node, 0U);
    ASSERT_NE(main, nullptr);
  }

  void AddConstant(uint32_t input, uint64_t value) {
    auto desc = std::make_shared<ge::OpDesc>("scalar_" + std::to_string(input), "Const");
    ASSERT_EQ(desc->AddOutputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(ge::AttrUtils::SetZeroCopyBytes(
        desc, kConstValue, ge::Buffer::CopyFrom(reinterpret_cast<const uint8_t *>(&value), sizeof(value))));
    auto *constant = graph.AddNode(desc);
    ASSERT_NE(constant, nullptr);
    ASSERT_NE(graph.AddEdge(constant, 0, consumer, input), nullptr);
  }
};

TEST(ExecutionPlanCoverageUT, MaterializesAndFoldsOnlyDeclaredConstInput) {
  GertRuntimeStub stub;
  MaterializedRestoreGraph graph;
  ASSERT_NO_FATAL_FAILURE(graph.Build());
  for (const auto policy : {ProgramPlanType::kSequential, ProgramPlanType::kStructuredTopological}) {
    ProgramBlock block;
    ASSERT_EQ(ExecutionPlanCollector().Collect(*graph.main, graph.normalizer, policy, block), ge::GRAPH_SUCCESS);
    ASSERT_EQ(block.kernels.size(), 1U);
    const auto &kernel = block.kernels[0U];
    EXPECT_EQ(kernel.execution_node_name, "restore_consumer");
    EXPECT_EQ(kernel.impl_type, KernelImplType::kCodegenImpl);
    ASSERT_NE(kernel.code_builder, nullptr);
    ASSERT_EQ(kernel.inputs.size(), 2U);
    EXPECT_EQ(kernel.compile_time_const_chain_indices, (std::vector<uint32_t>{kernel.inputs[0U].chain_index}));
    ASSERT_EQ(block.regions.size(), 1U);
    ASSERT_EQ(block.regions[0U].steps.size(), 1U);
    EXPECT_EQ(block.regions[0U].steps[0U].kernel_index, 0U);
  }
}

class ResourceBindingBuilder final : public KernelCodeBuilder {
 public:
  ge::graphStatus Collect(const KernelCollectContext &context, KernelProgramInfo &info) override {
    int64_t type = 0;
    if (!ge::AttrUtils::GetInt(context.node.GetOpDescBarePtr(), "resource_type", type)) {
      return ge::GRAPH_PARAM_INVALID;
    }
    info.execution_node_name = context.node.GetNamePtr();
    info.kernel_type = context.node.GetTypePtr();
    for (size_t i = 0U; i < context.input_chain_indices.size(); ++i) {
      info.inputs.push_back({context.input_chain_indices[i], static_cast<Om2ValueType>(type)});
    }
    return ge::GRAPH_SUCCESS;
  }
};
REGISTER_KERNEL_CODE_BUILDER("Om2ResourceBindingUT", ResourceBindingBuilder);

void SetBindingGraphResources(MaterializedRestoreGraph &fixture, Om2ValueType type, const ge::OpKernelBinPtr *binary) {
  fixture.consumer->GetOpDescBarePtr()->SetType("Om2ResourceBindingUT");
  ASSERT_TRUE(ge::AttrUtils::SetInt(fixture.consumer->GetOpDescBarePtr(), "resource_type", static_cast<int64_t>(type)));
  const uint8_t resource[] = {1U, 2U};
  for (const auto *name : {kBuffer, kComputeNodeInfo, kKernelExtendInfo, kModelDesc}) {
    ASSERT_TRUE(
        ge::AttrUtils::SetZeroCopyBytes(&fixture.graph, name, ge::Buffer::CopyFrom(resource, sizeof(resource))));
  }
  if (type != Om2ValueType::kGeKernelBinPtr) {
    return;
  }
  for (const auto *node : fixture.graph.GetAllNodes()) {
    if (std::string(node->GetTypePtr()) == "Const") {
      ASSERT_TRUE(ge::AttrUtils::SetZeroCopyBytes(
          node->GetOpDescBarePtr(), kConstValue,
          ge::Buffer::CopyFrom(reinterpret_cast<const uint8_t *>(&binary), sizeof(binary))));
    }
  }
}

TEST(ExecutionPlanCoverageUT, ProgramCollectionBindsRegistryAndBinaryConstantsAtLoad) {
  struct Binding {
    Om2ValueType type;
    ChainBindingKind kind;
  };
  const Binding cases[]{{Om2ValueType::kGertOpImplSpaceRegistryV2Ptr, ChainBindingKind::kSpaceRegistry},
                        {Om2ValueType::kGertCustomOpRegistryPtr, ChainBindingKind::kCustomOpRegistry},
                        {Om2ValueType::kGeKernelBinPtr, ChainBindingKind::kGeKernelBinary}};
  const auto binary = std::make_shared<ge::OpKernelBin>("binary", std::vector<char>{'a', 'b', 'c'});
  for (const auto &entry : cases) {
    GertRuntimeStub stub;
    MaterializedRestoreGraph fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.Build());
    ASSERT_NO_FATAL_FAILURE(SetBindingGraphResources(fixture, entry.type, &binary));
    ProgramInfo info;
    ASSERT_EQ(ProgramInfoCollector().Collect(fixture.graph, info), ge::GRAPH_SUCCESS);
    ASSERT_EQ(info.main.kernels.size(), 1U);
    ASSERT_EQ(info.main.kernels[0U].inputs.size(), 2U);
    for (const auto &port : info.main.kernels[0U].inputs) {
      ASSERT_LT(port.chain_index, info.chains.size());
      const auto &chain = info.chains[port.chain_index];
      EXPECT_EQ(chain.source_kind, ChainSourceKind::kConstant);
      EXPECT_EQ(chain.binding_phase, ChainBindingPhase::kLoad);
      EXPECT_EQ(chain.binding_kind, entry.kind);
      if (entry.kind == ChainBindingKind::kGeKernelBinary) {
        EXPECT_EQ(info.binary_resource_keys.at(chain.index),
                  GetKernelBinaryKey(binary->GetBinData(), binary->GetBinDataSize()));
      }
    }
    EXPECT_TRUE(info.exec_const_entries.empty());
    EXPECT_TRUE(info.exec_const_blob.empty());
    EXPECT_EQ(info.resources.buffer, (std::vector<uint8_t>{1U, 2U}));
  }
}

void CheckRt2PriorityOrder(const std::shared_ptr<ge::ExecuteGraph> &graph, ge::FastNode *feed, ge::FastNode *constant,
                           const ProgramBlock &om2) {
  // Invoke the actual RT2 ready-queue reader without executing the graph or its kernels.
  SymbolsToValue symbols;
  GraphExecutorBuilder graph_builder({nullptr, nullptr}, graph, &symbols);
  SequentialExecutionDataBuilder rt2_builder(graph_builder);
  GraphNode graph_nodes;
  TopologicalResourceGuard guard;
  AsyncAnyValue feed_value{};
  rt2_builder.graph_async_value_.nodes_to_output_values[feed] = {&feed_value};
  ASSERT_EQ(rt2_builder.ReadInNodesByPriority(graph_nodes, &guard), ge::GRAPH_SUCCESS);
  std::vector<std::string> rt2_names;
  for (const auto &entry : rt2_builder.GetOrderedGraphToExeNodes()) {
    if (entry.first != constant) {
      rt2_names.emplace_back(entry.first->GetNamePtr());
    }
  }
  std::vector<std::string> om2_names;
  for (const auto &step : om2.regions[om2.root_region_index].steps) {
    om2_names.push_back(om2.kernels[step.kernel_index].execution_node_name);
  }
  EXPECT_EQ(rt2_names, (std::vector<std::string>{"C", "D", "A", "B"}));
  EXPECT_EQ(om2_names, rt2_names);
}

TEST(ExecutionOrderPriorityUT, StableFifoWithFeedsMatchesRt2SequentialPriority) {
  auto graph = std::make_shared<ge::ExecuteGraph>("priority_fifo");
  const auto add_node = [&](const char *name, const char *type, size_t inputs, size_t outputs) {
    auto desc = std::make_shared<ge::OpDesc>(name, type);
    for (size_t i = 0U; i < inputs; ++i) {
      (void)desc->AddInputDesc(ge::GeTensorDesc());
    }
    for (size_t i = 0U; i < outputs; ++i) {
      (void)desc->AddOutputDesc(ge::GeTensorDesc());
    }
    return graph->AddNode(desc);
  };
  auto *feed = add_node("feed", "Data", 0U, 1U);
  auto *constant = add_node("constant", "Const", 0U, 1U);
  auto *a = add_node("A", "NoOp", 1U, 0U);
  auto *b = add_node("B", "NoOp", 1U, 0U);
  auto *c = add_node("C", "NoOp", 0U, 0U);
  auto *d = add_node("D", "NoOp", 0U, 0U);
  ASSERT_TRUE(ge::AttrUtils::SetInt(feed->GetOpDescBarePtr(), "index", 0));
  ASSERT_NE(graph->AddEdge(feed, 0, a, 0), nullptr);
  ASSERT_NE(graph->AddEdge(constant, 0, b, 0), nullptr);

  for (const bool explicit_priority : {false, true}) {
    if (explicit_priority) {
      for (auto *node : graph->GetDirectNode()) {
        ASSERT_TRUE(ge::AttrUtils::SetInt(node->GetOpDescBarePtr(), "priority", -7));
      }
    }
    std::vector<const ge::FastNode *> order;
    ASSERT_EQ(ExecutionOrderCollector().Collect(*graph, {}, ExecutionOrderPolicy::kPriorityAllNodes, order),
              ge::GRAPH_SUCCESS);
    EXPECT_EQ(order, (std::vector<const ge::FastNode *>{feed, constant, c, d, a, b}));
    ASSERT_EQ(ExecutionOrderCollector().Collect(*graph, {}, ExecutionOrderPolicy::kPriority, order), ge::GRAPH_SUCCESS);
    EXPECT_EQ(order, (std::vector<const ge::FastNode *>{a, b, c, d}));

    ChainNormalizer normalizer;
    std::vector<ChainInfo> chains;
    EquivalentDataEdges equivalents;
    ASSERT_EQ(equivalents.UpdateEquivalentEdges(graph.get()), ge::GRAPH_SUCCESS);
    ASSERT_EQ(normalizer.AllocateGraphChains(graph->GetAllNodes(), chains), ge::GRAPH_SUCCESS);
    ProgramBlock om2;
    ASSERT_EQ(ExecutionPlanCollector().Collect(*graph, normalizer, ProgramPlanType::kSequential, om2),
              ge::GRAPH_SUCCESS);

    ASSERT_NO_FATAL_FAILURE(CheckRt2PriorityOrder(graph, feed, constant, om2));
  }
}

class ChainSourceFixture {
 public:
  void Build(const char *type, const int64_t index) {
    auto desc = std::make_shared<ge::OpDesc>("source", type);
    ASSERT_EQ(desc->AddOutputDesc(ge::GeTensorDesc()), ge::GRAPH_SUCCESS);
    ASSERT_TRUE(ge::AttrUtils::SetInt(desc, kFeedIndex, index));
    ASSERT_NE(graph.AddNode(desc), nullptr);
    EquivalentDataEdges equivalents;
    ASSERT_EQ(equivalents.UpdateEquivalentEdges(&graph), ge::GRAPH_SUCCESS);
    ASSERT_EQ(normalizer.AllocateGraphChains(graph.GetAllNodes(), chains), ge::GRAPH_SUCCESS);
    ASSERT_EQ(chains.size(), 1U);
  }

  ge::graphStatus Record(const bool defer = false) {
    return normalizer.RecordChainSources(graph.GetAllNodes(), chains, defer);
  }

  ge::ExecuteGraph graph{"chain_sources"};
  ChainNormalizer normalizer;
  std::vector<ChainInfo> chains;
};

TEST(ChainNormalizerCoverageUT, RetainsRuntimeBindingAndRejectsDifferentSourceIndex) {
  ChainSourceFixture fixture;
  const auto events = static_cast<int64_t>(ExecuteArgIndex::kRtEvents);
  ASSERT_NO_FATAL_FAILURE(fixture.Build("Data", events));
  ASSERT_EQ(fixture.Record(), ge::GRAPH_SUCCESS);
  const auto &chain = fixture.chains[0U];
  EXPECT_EQ(chain.source_kind, ChainSourceKind::kRuntimeBinding);
  EXPECT_EQ(chain.binding_phase, ChainBindingPhase::kRun);
  EXPECT_EQ(chain.binding_kind, ChainBindingKind::kRuntimeEvents);
  ASSERT_EQ(fixture.Record(), ge::GRAPH_SUCCESS);
  fixture.chains[0U].source_index = static_cast<int64_t>(ExecuteArgIndex::kNotifies);
  EXPECT_NE(fixture.Record(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(chain.source_index, static_cast<int64_t>(ExecuteArgIndex::kNotifies));
  EXPECT_EQ(chain.binding_kind, ChainBindingKind::kRuntimeEvents);
}

TEST(ChainNormalizerCoverageUT, RejectsRuntimeBindingKindConflictWithoutOverwritingSource) {
  ChainSourceFixture fixture;
  const auto events = static_cast<int64_t>(ExecuteArgIndex::kRtEvents);
  ASSERT_NO_FATAL_FAILURE(fixture.Build("Data", events));
  ASSERT_EQ(fixture.Record(), ge::GRAPH_SUCCESS);
  fixture.chains[0U].binding_kind = ChainBindingKind::kNotifies;
  EXPECT_NE(fixture.Record(), ge::GRAPH_SUCCESS);
  EXPECT_EQ(fixture.chains[0U].source_kind, ChainSourceKind::kRuntimeBinding);
  EXPECT_EQ(fixture.chains[0U].source_index, events);
  EXPECT_EQ(fixture.chains[0U].binding_kind, ChainBindingKind::kNotifies);
}

TEST(ChainNormalizerCoverageUT, RetainsModelIoSourcesAndRejectsDifferentIndices) {
  struct Case {
    const char *type;
    bool defer;
    ChainSourceKind kind;
    int64_t index;
  };
  for (const auto &item :
       {Case{"Data", false, ChainSourceKind::kModelInput, 0}, Case{"Data", true, ChainSourceKind::kUnresolvedFeed, 0},
        Case{"OutputData", false, ChainSourceKind::kModelOutput, kInvalidChainSourceIndex}}) {
    SCOPED_TRACE(item.type);
    SCOPED_TRACE(item.defer);
    ChainSourceFixture fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.Build(item.type, 0));
    ASSERT_EQ(fixture.Record(item.defer), ge::GRAPH_SUCCESS);
    EXPECT_EQ(fixture.chains[0U].source_kind, item.kind);
    EXPECT_EQ(fixture.chains[0U].source_index, item.index);
    ASSERT_EQ(fixture.Record(item.defer), ge::GRAPH_SUCCESS);
    fixture.chains[0U].source_index = 1;
    EXPECT_NE(fixture.Record(item.defer), ge::GRAPH_SUCCESS);
    EXPECT_EQ(fixture.chains[0U].source_index, 1);
    EXPECT_EQ(fixture.chains[0U].source_kind, item.kind);
  }
}

TEST(ChainNormalizerCoverageUT, RejectsConflictingAndPrivateExistingSources) {
  for (const auto kind : {ChainSourceKind::kConstant, ChainSourceKind::kModelOutput, ChainSourceKind::kKernelPrivate}) {
    SCOPED_TRACE(static_cast<uint32_t>(kind));
    ChainSourceFixture fixture;
    ASSERT_NO_FATAL_FAILURE(fixture.Build("Data", 0));
    fixture.chains[0U].source_kind = kind;
    fixture.chains[0U].source_index = 7;
    EXPECT_NE(fixture.Record(), ge::GRAPH_SUCCESS);
    EXPECT_EQ(fixture.chains[0U].source_kind, kind);
    EXPECT_EQ(fixture.chains[0U].source_index, 7);
    EXPECT_EQ(fixture.chains[0U].binding_phase, ChainBindingPhase::kNone);
    EXPECT_EQ(fixture.chains[0U].binding_kind, ChainBindingKind::kNone);
  }
}

}  // namespace
}  // namespace om2
}  // namespace gert
