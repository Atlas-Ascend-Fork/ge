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
#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <vector>
#include "common/bg_test.h"
#include "common/share_graph.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "exe_graph/runtime/continuous_buffer.h"
#include "exe_graph/runtime/compute_node_info.h"
#include "faker/ge_model_builder.h"
#include "faker/global_data_faker.h"
#include "faker/model_desc_holder_faker.h"
#include "graph/fast_graph/fast_node.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/execute_graph_utils.h"
#include "graph/utils/fast_node_utils.h"
#include "lowering/execute_graph_preparer.h"
#include "lowering/graph_converter.h"
#include "lowering/model_converter.h"
#include "runtime/model_desc.h"
#include "stub/gert_runtime_stub.h"

namespace gert {
namespace {
struct VariantViews {
  ge::ExecuteGraphPtr primary;
  ge::ExecuteGraphPtr extra;
};
ge::GeRootModelPtr RankRootModel() {
  auto graph = ShareGraph::BuildRankGraph();
  EXPECT_EQ(graph->TopologicalSorting(), ge::GRAPH_SUCCESS);
  return GeModelBuilder(graph).BuildGeRootModel();
}
std::vector<const ge::ExecuteGraph *> RegisteredGraphs(const ge::ExecuteGraph *root) {
  std::vector<const ge::ExecuteGraph *> graphs{root};
  std::set<const ge::ExecuteGraph *> seen{root};
  for (size_t i = 0U; i < graphs.size(); ++i) {
    for (const auto *child : graphs[i]->GetAllSubgraphs()) {
      if (seen.insert(child).second) {
        graphs.push_back(child);
      }
    }
  }
  return graphs;
}
std::vector<const ge::FastNode *> OwnedNodes(const ge::ExecuteGraph *root) {
  std::vector<const ge::FastNode *> nodes;
  for (const auto *graph : RegisteredGraphs(root)) {
    for (const auto *node : graph->GetDirectNode()) {
      nodes.push_back(node);
    }
  }
  return nodes;
}
void CheckMainCopies(const VariantViews &views) {
  const auto *primary = ge::ExecuteGraphUtils::FindFirstNodeMatchType(views.primary.get(), "Main");
  const auto *extra = ge::ExecuteGraphUtils::FindFirstNodeMatchType(views.extra.get(), "Main");
  if (primary == nullptr && extra == nullptr) {
    return;
  }
  ASSERT_NE(primary, nullptr);
  ASSERT_NE(extra, nullptr);
  auto *primary_main = ge::FastNodeUtils::GetSubgraphFromNode(primary, 0U);
  auto *extra_main = ge::FastNodeUtils::GetSubgraphFromNode(extra, 0U);
  ASSERT_NE(primary_main, nullptr);
  ASSERT_NE(extra_main, nullptr);
  EXPECT_NE(primary_main, extra_main);
  EXPECT_FALSE(primary_main->GetDirectNode().empty());
  EXPECT_FALSE(extra_main->GetDirectNode().empty());
}
void CheckIndependentViews(const VariantViews &views) {
  ASSERT_NE(views.primary, nullptr);
  ASSERT_NE(views.extra, nullptr);
  ASSERT_NE(views.primary, views.extra);
  std::set<const ge::ExecuteGraph *> primary_graphs;
  for (const auto *graph : RegisteredGraphs(views.primary.get())) {
    ASSERT_NE(graph, nullptr);
    primary_graphs.insert(graph);
  }
  for (const auto *graph : RegisteredGraphs(views.extra.get())) {
    ASSERT_NE(graph, nullptr);
    EXPECT_EQ(primary_graphs.count(graph), 0U);
  }
  std::set<const ge::FastNode *> nodes;
  std::set<const ge::OpDesc *> descriptors;
  for (const auto *node : OwnedNodes(views.primary.get())) {
    ASSERT_NE(node, nullptr);
    ASSERT_NE(node->GetOpDescBarePtr(), nullptr);
    nodes.insert(node);
    descriptors.insert(node->GetOpDescBarePtr());
  }
  ASSERT_FALSE(nodes.empty());
  const auto extra_nodes = OwnedNodes(views.extra.get());
  ASSERT_FALSE(extra_nodes.empty());
  for (const auto *node : extra_nodes) {
    ASSERT_NE(node, nullptr);
    ASSERT_NE(node->GetOpDescBarePtr(), nullptr);
    EXPECT_EQ(nodes.count(node), 0U);
    EXPECT_EQ(descriptors.count(node->GetOpDescBarePtr()), 0U);
  }
  ASSERT_NO_FATAL_FAILURE(CheckMainCopies(views));
}

void ReadTable(const ge::ExecuteGraphPtr &view, const char *key, ge::Buffer &bytes, const ContinuousBuffer *&table) {
  ASSERT_TRUE(ge::AttrUtils::GetZeroCopyBytes(view.get(), key, bytes));
  ASSERT_NE(bytes.GetData(), nullptr);
  ASSERT_GE(bytes.GetSize(), sizeof(ContinuousBuffer));
  table = reinterpret_cast<const ContinuousBuffer *>(bytes.GetData());
  ASSERT_LE(table->GetNum(), (bytes.GetSize() - sizeof(ContinuousBuffer)) / sizeof(size_t));
  ASSERT_GT(table->GetNum(), 0U);
  ASSERT_LE(table->GetTotalLength(), bytes.GetSize());
}
void CheckComputeIndexes(const ge::ExecuteGraphPtr &view) {
  ge::Buffer info_bytes;
  ge::Buffer strings;
  const ContinuousBuffer *infos = nullptr;
  const ContinuousBuffer *pool = nullptr;
  ASSERT_NO_FATAL_FAILURE(ReadTable(view, kComputeNodeInfo, info_bytes, infos));
  ASSERT_NO_FATAL_FAILURE(ReadTable(view, kBuffer, strings, pool));
  size_t indexed = 0U;
  bool rank = false;
  for (const auto *node : OwnedNodes(view.get())) {
    int64_t index = -1;
    if (!ge::AttrUtils::GetInt(node->GetOpDescBarePtr(), kComputeNodeIndex, index)) {
      continue;
    }
    ASSERT_GE(index, 0);
    ASSERT_LT(static_cast<size_t>(index), infos->GetNum());
    const auto *info = infos->Get<ComputeNodeInfo>(static_cast<size_t>(index));
    ASSERT_NE(info, nullptr);
    const auto name_index = reinterpret_cast<size_t>(info->GetNodeName());
    ASSERT_LT(name_index, pool->GetNum());
    const auto *name = pool->Get<char>(name_index);
    ASSERT_NE(name, nullptr);
    rank = rank || std::string(name) == "Rank";
    ++indexed;
  }
  EXPECT_GT(indexed, 0U);
  EXPECT_TRUE(rank);
}
void ReadPrepareInput(const ge::ExecuteGraphPtr &view, const ge::ComputeGraphPtr &compute,
                      ExecuteGraphPrepareInput &input) {
  ge::Buffer info_bytes;
  ge::Buffer strings;
  const ContinuousBuffer *infos = nullptr;
  const ContinuousBuffer *pool = nullptr;
  ASSERT_NO_FATAL_FAILURE(ReadTable(view, kComputeNodeInfo, info_bytes, infos));
  ASSERT_NO_FATAL_FAILURE(ReadTable(view, kBuffer, strings, pool));
  for (size_t index = 0U; index < infos->GetNum(); ++index) {
    const auto *info = infos->Get<ComputeNodeInfo>(index);
    ASSERT_NE(info, nullptr);
    const auto name_index = reinterpret_cast<size_t>(info->GetNodeName());
    ASSERT_LT(name_index, pool->GetNum());
    const auto *name = pool->Get<char>(name_index);
    ASSERT_NE(name, nullptr);
    const auto node = compute->FindNode(name);
    ASSERT_NE(node, nullptr);
    input.indexes_to_compute_node_id.push_back(node->GetOpDesc()->GetId());
  }
}
void CheckPreparedPostconditions(const ge::ExecuteGraphPtr &view) {
  const auto nodes = OwnedNodes(view.get());
  for (const auto *node : nodes) {
    const auto id = node->GetOpDescBarePtr()->GetId();
    ASSERT_GE(id, 0);
    ASSERT_LT(static_cast<size_t>(id), nodes.size());
    for (const auto *edge : node->GetAllInDataEdgesRef()) {
      if (edge != nullptr) {
        EXPECT_LT(edge->src->GetOpDescBarePtr()->GetId(), id);
      }
    }
    for (const auto *edge : node->GetAllInControlEdgesRef()) {
      if (edge != nullptr) {
        EXPECT_LT(edge->src->GetOpDescBarePtr()->GetId(), id);
      }
    }
  }
  const auto *main_node = ge::ExecuteGraphUtils::FindFirstNodeMatchType(view.get(), "Main");
  ASSERT_NE(main_node, nullptr);
  const auto *main = ge::FastNodeUtils::GetSubgraphFromNode(main_node, 0U);
  ASSERT_NE(main, nullptr);
  ASSERT_FALSE(main->GetDirectNode().empty());
  for (const auto *node : OwnedNodes(main)) {
    int64_t priority = 0;
    EXPECT_TRUE(ge::AttrUtils::GetInt(node->GetOpDescBarePtr(), "priority", priority));
  }
}
void CheckSerializedView(const ge::ExecuteGraphPtr &view, int64_t streams, int64_t attached = 0) {
  ASSERT_NE(view, nullptr);
  ASSERT_NO_FATAL_FAILURE(CheckPreparedPostconditions(view));
  for (const auto *key : {kModelDesc, kComputeNodeInfo, kBuffer}) {
    ge::Buffer bytes;
    const ContinuousBuffer *table = nullptr;
    ASSERT_NO_FATAL_FAILURE(ReadTable(view, key, bytes, table));
    if (std::string(key) == kModelDesc) {
      const auto *desc = table->Get<ModelDesc>(table->GetNum() - 1U);
      ASSERT_NE(desc, nullptr);
      EXPECT_EQ(desc->GetInputNum(), 1U);
      EXPECT_EQ(desc->GetOutputNum(), 1U);
      EXPECT_EQ(desc->GetReusableStreamNum(), streams);
      EXPECT_EQ(desc->GetAttachedStreamNum(), attached);
    }
  }
  ASSERT_NO_FATAL_FAILURE(CheckComputeIndexes(view));
}
void CheckGePreparationProgress(ge::ExecuteGraph &view, const ExecuteGraphPrepareInput &input) {
  ExecuteGraphPrepareResult result;
  // This view already passed GE lowering/common optimization; retain that provenance during finalization.
  result.MarkDone(PrepareStep::kOptimized);
  ASSERT_EQ(PrepareExecuteGraph(view, {}, input, result), ge::GRAPH_SUCCESS);
  for (auto step : {PrepareStep::kOptimized, PrepareStep::kSorted, PrepareStep::kPrioritized}) {
    EXPECT_TRUE(result.IsDone(step));
  }
  const auto nodes = view.GetAllNodes();
  ASSERT_EQ(PrepareExecuteGraph(view, {}, input, result), ge::GRAPH_SUCCESS);
  EXPECT_EQ(view.GetAllNodes(), nodes);
}
enum class BuildBehavior { kCopy, kNoExtra, kFailure, kAlias, kInvalidExtra };
struct VariantBuildProbe {
  BuildBehavior behavior = BuildBehavior::kCopy;
  size_t calls = 0U;
  int64_t streams = -1;
  int64_t attached = -1;
  bool before_serialization = false;
  bool request_was_cleared = false;
  size_t equivalent_allocators = 0U;
  const LoweringGlobalData *global_data = nullptr;
  const ExecuteGraphVariantRequest *request = nullptr;
  std::weak_ptr<ge::ExecuteGraph> candidate;
};
VariantBuildProbe *active_build_probe = nullptr;
class ScopedVariantBuildProbe {
 public:
  explicit ScopedVariantBuildProbe(VariantBuildProbe &probe) : previous_(active_build_probe) {
    active_build_probe = &probe;
  }
  ~ScopedVariantBuildProbe() {
    active_build_probe = previous_;
  }

 private:
  VariantBuildProbe *previous_;
};
void CheckGlobalAllocatorEquivalence(const ge::ExecuteGraph &source, VariantBuildProbe &probe) {
  if (probe.global_data == nullptr) {
    return;
  }
  const auto nodes = OwnedNodes(&source);
  for (int32_t placement = 0; placement < kTensorPlacementEnd; ++placement) {
    const AllocatorDesc desc{static_cast<TensorPlacement>(placement), AllocatorUsage::kAllocNodeOutput};
    const auto init = probe.global_data->GetInitL2Allocator(desc);
    const auto main = probe.global_data->GetMainL2Allocator(kDefaultMainStreamId, desc);
    if (init != nullptr && main != nullptr) {
      ++probe.equivalent_allocators;
      EXPECT_NE(std::find(nodes.begin(), nodes.end(), init->GetFastNode()), nodes.end());
      EXPECT_NE(std::find(nodes.begin(), nodes.end(), main->GetFastNode()), nodes.end());
    }
  }
}
void CheckMovedAllocatorConsumer(const ge::ExecuteGraph &source, const LoweringGlobalData &global_data) {
  const auto nodes = OwnedNodes(&source);
  const auto found = std::find_if(nodes.begin(), nodes.end(), [](const auto *node) {
    return std::string(node->GetTypePtr()) == "VariantInvariantValue";
  });
  ASSERT_NE(found, nodes.end());
  const auto *consumer = *found;
  const auto *owner = consumer->GetExtendInfo()->GetOwnerGraphBarePtr();
  ASSERT_NE(owner, nullptr);
  ASSERT_NE(owner->GetParentNodeBarePtr(), nullptr);
  EXPECT_STREQ(owner->GetParentNodeBarePtr()->GetTypePtr(), "Init");
  const auto input = consumer->GetInDataEdgeByIndex(0);
  ASSERT_NE(input, nullptr);
  const auto allocator = global_data.GetInitL2Allocator({kOnHost, AllocatorUsage::kAllocNodeOutput});
  ASSERT_NE(allocator, nullptr);
  EXPECT_EQ(input->src, allocator->GetFastNode());
}
void InstallAllocatorInvariant(GertRuntimeStub &runtime) {
  static const auto original = NodeConverterRegistry::GetInstance().FindNodeConverter("Rank");
  ASSERT_NE(original, nullptr);
  runtime.GetConverterStub().Register("Rank", [](const ge::NodePtr &node, const LowerInput &input) {
    auto result = original(node, input);
    const auto allocator = input.global_data->GetOrCreateAllocator({kOnHost, AllocatorUsage::kAllocNodeOutput});
    const size_t value = 7U;
    const auto constant = bg::ValueHolder::CreateConst(&value, sizeof(value));
    const auto consumer = bg::ValueHolder::CreateSingleDataOutput("VariantInvariantValue", {allocator, constant});
    EXPECT_NE(consumer, nullptr);
    EXPECT_FALSE(result.order_holders.empty());
    if (consumer != nullptr && !result.order_holders.empty()) {
      EXPECT_EQ(result.order_holders[0]->AppendInputs({consumer}), ge::GRAPH_SUCCESS);
    }
    return result;
  });
}
void RecordVariantBuild(const ge::ExecuteGraph &source, const ModelDesc &desc, VariantBuildProbe &probe) {
  ++probe.calls;
  probe.streams = desc.GetReusableStreamNum();
  probe.attached = desc.GetAttachedStreamNum();
  probe.request_was_cleared = probe.request != nullptr && probe.request->extra == nullptr;
  probe.before_serialization = !source.HasAttr(kComputeNodeInfo) && !source.HasAttr(kBuffer);
  EXPECT_TRUE(probe.before_serialization);
  for (const auto *node : OwnedNodes(&source)) {
    EXPECT_FALSE(node->GetOpDescBarePtr()->HasAttr("priority"));
  }
  CheckGlobalAllocatorEquivalence(source, probe);
  if (probe.global_data != nullptr) {
    CheckMovedAllocatorConsumer(source, *probe.global_data);
  }
}
ge::graphStatus BuildVariant(const ge::ExecuteGraph &source, const ModelDesc &desc, const LoweringOption &,
                             ge::ExecuteGraphPtr &extra) {
  if (active_build_probe == nullptr) {
    return ge::GRAPH_FAILED;
  }
  auto &probe = *active_build_probe;
  RecordVariantBuild(source, desc, probe);
  if (probe.behavior == BuildBehavior::kNoExtra) {
    return ge::GRAPH_SUCCESS;
  }
  if (probe.behavior == BuildBehavior::kAlias) {
    extra = ge::ExecuteGraphPtr(const_cast<ge::ExecuteGraph *>(&source), [](ge::ExecuteGraph *) {});
  } else {
    extra = std::make_shared<ge::ExecuteGraph>("callback_extra");
    if (probe.behavior != BuildBehavior::kInvalidExtra) {
      const auto status = ge::ExecuteGraphUtils::CopyGraph(source, *extra);
      if (status != ge::GRAPH_SUCCESS) {
        return status;
      }
    }
  }
  probe.candidate = extra;
  return probe.behavior == BuildBehavior::kFailure ? ge::GRAPH_FAILED : ge::GRAPH_SUCCESS;
}
ExecuteGraphVariantRequest BuildRequest() {
  ExecuteGraphVariantRequest request;
  request.build = BuildVariant;
  request.extra = std::make_shared<ge::ExecuteGraph>("stale_output");
  return request;
}
void CheckRequestSuccess(const VariantBuildProbe &probe, const VariantViews &views, int64_t streams,
                         int64_t attached = 0) {
  EXPECT_EQ(probe.calls, 1U);
  EXPECT_TRUE(probe.request_was_cleared);
  EXPECT_TRUE(probe.before_serialization);
  EXPECT_EQ(probe.streams, streams);
  EXPECT_EQ(probe.attached, attached);
  ASSERT_NO_FATAL_FAILURE(CheckSerializedView(views.primary, streams, attached));
  if (probe.behavior == BuildBehavior::kCopy) {
    ASSERT_NO_FATAL_FAILURE(CheckIndependentViews(views));
    ASSERT_NO_FATAL_FAILURE(CheckSerializedView(views.extra, streams, attached));
  } else {
    EXPECT_EQ(views.extra, nullptr);
  }
}
std::vector<ge::NodePtr> ComputeNodes(const ge::ComputeGraphPtr &graph) {
  std::vector<ge::NodePtr> nodes;
  for (const auto &node : graph->GetAllNodes()) {
    nodes.push_back(node);
  }
  return nodes;
}
void CheckModelRequestGuard(VariantBuildProbe &probe, bool for_compilation, bool fallback, bool has_builder) {
  const auto root = RankRootModel();
  ASSERT_NE(root, nullptr);
  ASSERT_EQ(root->GetFlattenGraph(), nullptr);
  const auto original_nodes = ComputeNodes(root->GetRootGraph());
  auto request = BuildRequest();
  probe.request = &request;
  request.build = has_builder ? BuildVariant : nullptr;
  ModelConverter::Args args;
  args.for_om2 = for_compilation;
  EXPECT_EQ(ModelConverter().ConvertGeModelToExecuteGraph(root, args, fallback, &request), nullptr);
  EXPECT_EQ(request.extra, nullptr);
  EXPECT_EQ(probe.calls, 0U);
  EXPECT_EQ(root->GetFlattenGraph(), nullptr);
  EXPECT_EQ(ComputeNodes(root->GetRootGraph()), original_nodes);
}
void CheckGraphRequestGuard(VariantBuildProbe &probe) {
  const auto root = RankRootModel();
  ASSERT_NE(root, nullptr);
  auto global = GlobalDataFaker(root).Build();
  auto holder = ModelDescHolderFaker().Build();
  const auto original_flatten = root->GetFlattenGraph();
  const auto original_nodes = ComputeNodes(root->GetRootGraph());
  auto request = BuildRequest();
  probe.request = &request;
  request.build = nullptr;
  EXPECT_EQ(GraphConverter().SetModelDescHolder(&holder).ConvertComputeGraphToExecuteGraph(root->GetRootGraph(), {},
                                                                                           global, &request),
            nullptr);
  EXPECT_EQ(request.extra, nullptr);
  EXPECT_EQ(probe.calls, 0U);
  EXPECT_EQ(root->GetFlattenGraph(), original_flatten);
  EXPECT_EQ(ComputeNodes(root->GetRootGraph()), original_nodes);
}
}  // namespace
class ExecuteGraphVariantRequestUT : public bg::BgTest {};

TEST_F(ExecuteGraphVariantRequestUT, OriginalThreeArgumentEntryPointsKeepTheirSignaturesAndSerialization) {
  using ModelEntry =
      ge::ExecuteGraphPtr (ModelConverter::*)(const ge::GeRootModelPtr &, const ModelConverter::Args &, bool);
  using GraphEntry = ge::ExecuteGraphPtr (GraphConverter::*)(const ge::ComputeGraphPtr &, const LoweringOption &,
                                                             LoweringGlobalData &) const;
  static_assert(sizeof(ModelConverter::Args) == 56U, "Keep the original Args layout");
  static_assert(sizeof(GraphConverter) == sizeof(void *), "Keep the original converter layout");
  const auto model_entry = static_cast<ModelEntry>(&ModelConverter::ConvertGeModelToExecuteGraph);
  const auto graph_entry = static_cast<GraphEntry>(&GraphConverter::ConvertComputeGraphToExecuteGraph);
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  VariantBuildProbe probe;
  const ScopedVariantBuildProbe scope(probe);
  ModelConverter converter;
  const auto model = RankRootModel();
  ASSERT_NE(model, nullptr);
  const auto primary = (converter.*model_entry)(model, {}, false);
  ASSERT_NO_FATAL_FAILURE(CheckSerializedView(primary, 1));
  const auto fallback = (converter.*model_entry)(model, {}, true);
  ASSERT_NO_FATAL_FAILURE(CheckSerializedView(fallback, 1));
  const auto root = RankRootModel();
  ASSERT_NE(root, nullptr);
  auto global = GlobalDataFaker(root).Build();
  auto holder = ModelDescHolderFaker().Build();
  GraphConverter graph_converter;
  graph_converter.SetModelDescHolder(&holder);
  const auto graph = (graph_converter.*graph_entry)(root->GetRootGraph(), {}, global);
  ASSERT_NO_FATAL_FAILURE(CheckSerializedView(graph, 1));
  EXPECT_EQ(probe.calls, 0U);
}

TEST_F(ExecuteGraphVariantRequestUT, ModelRequestSerializesIndependentGraphsWithOneSynchronousCallback) {
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  VariantBuildProbe probe;
  const ScopedVariantBuildProbe scope(probe);
  auto request = BuildRequest();
  probe.request = &request;
  ModelConverter::Args args;
  args.for_om2 = true;
  const auto primary = ModelConverter().ConvertGeModelToExecuteGraph(RankRootModel(), args, false, &request);
  ASSERT_NO_FATAL_FAILURE(CheckRequestSuccess(probe, {primary, request.extra}, 1));
}

TEST_F(ExecuteGraphVariantRequestUT, GraphRequestForwardsResourcesAndUsesRealGlobalDataBeforeFinalization) {
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  ASSERT_NO_FATAL_FAILURE(InstallAllocatorInvariant(runtime));
  const auto root = RankRootModel();
  ASSERT_NE(root, nullptr);
  auto global = GlobalDataFaker(root).Build();
  auto holder = ModelDescHolderFaker().Build(2, 0, 0, 1);
  VariantBuildProbe probe;
  probe.global_data = &global;
  const ScopedVariantBuildProbe scope(probe);
  auto request = BuildRequest();
  probe.request = &request;
  const auto primary = GraphConverter().SetModelDescHolder(&holder).ConvertComputeGraphToExecuteGraph(
      root->GetRootGraph(), {}, global, &request);
  ASSERT_NO_FATAL_FAILURE(CheckRequestSuccess(probe, {primary, request.extra}, 2, 1));
  EXPECT_GT(probe.equivalent_allocators, 0U);
}

TEST_F(ExecuteGraphVariantRequestUT, SuccessfulEmptyExtraClearsPreviousOutputAtBothEntries) {
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  for (const bool through_model : {false, true}) {
    SCOPED_TRACE(through_model);
    VariantBuildProbe probe;
    probe.behavior = BuildBehavior::kNoExtra;
    const ScopedVariantBuildProbe scope(probe);
    auto request = BuildRequest();
    probe.request = &request;
    const auto root = RankRootModel();
    ASSERT_NE(root, nullptr);
    ge::ExecuteGraphPtr primary;
    if (through_model) {
      ModelConverter::Args args;
      args.for_om2 = true;
      primary = ModelConverter().ConvertGeModelToExecuteGraph(root, args, false, &request);
    } else {
      auto global = GlobalDataFaker(root).Build();
      auto holder = ModelDescHolderFaker().Build();
      primary = GraphConverter().SetModelDescHolder(&holder).ConvertComputeGraphToExecuteGraph(root->GetRootGraph(), {},
                                                                                               global, &request);
    }
    ASSERT_NO_FATAL_FAILURE(CheckRequestSuccess(probe, {primary, request.extra}, 1));
  }
}

TEST_F(ExecuteGraphVariantRequestUT, InvalidRequestsClearOldOutputWithoutCallingBuilder) {
  ModelConverter converter;
  LoweringGlobalData global;
  VariantBuildProbe probe;
  const ScopedVariantBuildProbe scope(probe);
  auto request = BuildRequest();
  ModelConverter::Args args;
  args.for_om2 = true;
  EXPECT_EQ(converter.ConvertGeModelToExecuteGraph(nullptr, args, false, &request), nullptr);
  EXPECT_EQ(request.extra, nullptr);
  request = BuildRequest();
  EXPECT_EQ(GraphConverter().ConvertComputeGraphToExecuteGraph(nullptr, {}, global, &request), nullptr);
  EXPECT_EQ(request.extra, nullptr);
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  ASSERT_NO_FATAL_FAILURE(CheckModelRequestGuard(probe, true, false, false));
  ASSERT_NO_FATAL_FAILURE(CheckGraphRequestGuard(probe));
  ASSERT_NO_FATAL_FAILURE(CheckModelRequestGuard(probe, true, true, true));
  ASSERT_NO_FATAL_FAILURE(CheckModelRequestGuard(probe, false, false, true));
  EXPECT_EQ(probe.calls, 0U);
}

TEST_F(ExecuteGraphVariantRequestUT, CallbackFailuresAliasAndInvalidExtraPublishNoPartialGraph) {
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  for (const auto behavior : {BuildBehavior::kFailure, BuildBehavior::kAlias, BuildBehavior::kInvalidExtra}) {
    for (const bool through_model : {false, true}) {
      SCOPED_TRACE(static_cast<int>(behavior));
      SCOPED_TRACE(through_model);
      VariantBuildProbe probe;
      probe.behavior = behavior;
      const ScopedVariantBuildProbe scope(probe);
      auto request = BuildRequest();
      probe.request = &request;
      const auto root = RankRootModel();
      ASSERT_NE(root, nullptr);
      if (through_model) {
        ModelConverter::Args args;
        args.for_om2 = true;
        EXPECT_EQ(ModelConverter().ConvertGeModelToExecuteGraph(root, args, false, &request), nullptr);
      } else {
        auto global = GlobalDataFaker(root).Build();
        auto holder = ModelDescHolderFaker().Build();
        EXPECT_EQ(GraphConverter().SetModelDescHolder(&holder).ConvertComputeGraphToExecuteGraph(root->GetRootGraph(),
                                                                                                 {}, global, &request),
                  nullptr);
      }
      EXPECT_EQ(probe.calls, 1U);
      EXPECT_TRUE(probe.request_was_cleared);
      EXPECT_EQ(request.extra, nullptr);
      EXPECT_TRUE(probe.candidate.expired());
    }
  }
}

TEST_F(ExecuteGraphVariantRequestUT, ExplicitPassGroupsRejectDefaultAndPreserveCallerGraphOwnership) {
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  const auto source = ModelConverter().ConvertGeModelToExecuteGraph(RankRootModel(), {});
  ASSERT_NE(source, nullptr);
  const auto nodes = OwnedNodes(source.get());
  EXPECT_NE(RunExecuteGraphPasses(*source, {}, {}, ExecuteGraphPassGroup::kDefault), ge::GRAPH_SUCCESS);
  EXPECT_NE(RunExecuteGraphPasses(*source, {}, {}, static_cast<ExecuteGraphPassGroup>(255)), ge::GRAPH_SUCCESS);
  EXPECT_EQ(OwnedNodes(source.get()), nodes);
  for (const auto group : {ExecuteGraphPassGroup::kCommonOnly, ExecuteGraphPassGroup::kMultiThreadOnly}) {
    auto copy = std::make_shared<ge::ExecuteGraph>("pass_group");
    ASSERT_EQ(ge::ExecuteGraphUtils::CopyGraph(*source, *copy), ge::GRAPH_SUCCESS);
    EXPECT_EQ(RunExecuteGraphPasses(*copy, {}, {}, group), ge::GRAPH_SUCCESS);
    EXPECT_EQ(OwnedNodes(source.get()), nodes);
  }
}

TEST_F(ExecuteGraphVariantRequestUT, CompletedGePreparationStateKeepsGraphNodesStableOnReuse) {
  GertRuntimeStub runtime;
  runtime.StubByNodeTypes({"Rank"});
  const auto model = RankRootModel();
  ASSERT_NE(model, nullptr);
  const auto graph = ModelConverter().ConvertGeModelToExecuteGraph(model, {});
  ASSERT_NE(graph, nullptr);
  ExecuteGraphPrepareInput input;
  ASSERT_NO_FATAL_FAILURE(ReadPrepareInput(graph, model->GetRootGraph(), input));
  ASSERT_NO_FATAL_FAILURE(CheckGePreparationProgress(*graph, input));
}
TEST_F(ExecuteGraphVariantRequestUT, ComputeIndexCollectionValidatesBeforePublishingItsResult) {
  ge::ExecuteGraph graph("compute_indexes");
  auto *first = graph.AddNode(std::make_shared<ge::OpDesc>("first", "NoOp"));
  auto *second = graph.AddNode(std::make_shared<ge::OpDesc>("second", "NoOp"));
  ASSERT_NE(first, nullptr);
  ASSERT_NE(second, nullptr);
  first->GetOpDescBarePtr()->SetId(7);
  second->GetOpDescBarePtr()->SetId(8);
  std::vector<int64_t> indexes{99};
  ASSERT_EQ(CollectIndexesToComputeNodeId({first}, 2U, indexes), ge::GRAPH_SUCCESS);
  EXPECT_EQ(indexes, (std::vector<int64_t>{-1, -1}));
  for (const int64_t index : {-1, 2}) {
    ASSERT_TRUE(ge::AttrUtils::SetInt(first->GetOpDescBarePtr(), kComputeNodeIndex, index));
    EXPECT_NE(CollectIndexesToComputeNodeId({first}, 2U, indexes), ge::GRAPH_SUCCESS);
    EXPECT_EQ(indexes, (std::vector<int64_t>{-1, -1}));
  }
  EXPECT_NE(CollectIndexesToComputeNodeId({nullptr}, 2U, indexes), ge::GRAPH_SUCCESS);
  ASSERT_TRUE(ge::AttrUtils::SetInt(first->GetOpDescBarePtr(), kComputeNodeIndex, 1));
  ASSERT_TRUE(ge::AttrUtils::SetInt(second->GetOpDescBarePtr(), kComputeNodeIndex, 1));
  EXPECT_NE(CollectIndexesToComputeNodeId({first, second}, 2U, indexes), ge::GRAPH_SUCCESS);
  EXPECT_EQ(indexes, (std::vector<int64_t>{-1, -1}));
  ASSERT_EQ(CollectIndexesToComputeNodeId({first, first}, 2U, indexes), ge::GRAPH_SUCCESS);
  EXPECT_EQ(indexes, (std::vector<int64_t>{-1, 7}));
}
}  // namespace gert
