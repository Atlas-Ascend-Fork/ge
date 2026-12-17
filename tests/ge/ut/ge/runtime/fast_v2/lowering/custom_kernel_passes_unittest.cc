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

#include <string>
#include "core/executor/multi_thread_topological/execution_data/free_launch_relation.h"
#include "core/executor/multi_thread_topological/executor/schedule/producer/producers/kernel_tags/critical_section_config.h"
#include "exe_graph/lowering/exe_graph_attrs.h"
#include "graph/fast_graph/gert_graph_attributes.h"
#include "graph/utils/attr_utils.h"
#include "graph/utils/execute_graph_utils.h"
#include "lowering/pass/remove_launch_free_edge.h"
#include "lowering/pass/split_mixed_launch_memory.h"
#include "register/kernel_registry.h"

namespace gert {
namespace bg {
namespace {
constexpr int32_t kCopyH2DInputNum = 6;
constexpr char kCustomConsumerType[] = "CustomKernelConsumerForCustomKernelPassesUT";

UINT32 NoopKernel(KernelContext *) {
  return ge::GRAPH_SUCCESS;
}

// 在注册表中登记为 launch 类的 kernel，用它的类型名构造下发类节点。
REGISTER_KERNEL(LaunchNodeForCustomKernelPassesUT).RunFunc(NoopKernel).ConcurrentCriticalSectionKey(kKernelLaunch);
// 在注册表中登记为 memory 类的 kernel，用它的类型名构造内存生产者。
REGISTER_KERNEL(MemoryNodeForCustomKernelPassesUT).RunFunc(NoopKernel).ConcurrentCriticalSectionKey(kKernelUseMemory);

// 向图中加入一个节点，它的每个输入和输出都是一个 int64 标量。
ge::FastNode *AddNode(ge::ExecuteGraph &graph, const std::string &name, const char *const type, const int32_t input_num,
                      const int32_t output_num) {
  const auto desc = std::make_shared<ge::OpDesc>(name, type);
  const ge::GeTensorDesc port(ge::GeShape({1}), ge::FORMAT_ND, ge::DT_INT64);
  for (int32_t i = 0; i < input_num; ++i) {
    if (desc->AddInputDesc(port) != ge::GRAPH_SUCCESS) {
      return nullptr;
    }
  }
  for (int32_t i = 0; i < output_num; ++i) {
    if (desc->AddOutputDesc(port) != ge::GRAPH_SUCCESS) {
      return nullptr;
    }
  }
  return graph.AddNode(desc);
}

// 用只有一个输出的节点为 node 的每个输入提供数据。
bool FeedInputs(ge::ExecuteGraph &graph, ge::FastNode *const node, const int32_t input_num) {
  for (int32_t i = 0; i < input_num; ++i) {
    auto *const feed = AddNode(graph, node->GetName() + "_input" + std::to_string(i), "InnerData", 0, 1);
    if ((feed == nullptr) || (graph.AddEdge(feed, 0, node, i) == nullptr)) {
      return false;
    }
  }
  return true;
}

// 把节点标记为自定义 kernel，并为它声明类别。节点不向注册表登记。
void MarkCustomKernel(ge::FastNode *const node, const char *const category) {
  ASSERT_NE(node, nullptr);
  ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDescBarePtr(), attr::kCustomKernelSoPath, "libcustom.so"));
  ASSERT_TRUE(ge::AttrUtils::SetStr(node->GetOpDescBarePtr(), attr::kCustomKernelCategory, category));
}

bool HasControlEdge(const ge::FastNode *const src, const ge::FastNode *const dst) {
  for (const auto *const edge : src->GetAllOutControlEdges()) {
    if ((edge != nullptr) && (edge->dst == dst)) {
      return true;
    }
  }
  return false;
}

// 构造一个图：CopyH2D 的输出连接到一个自定义 kernel 节点和一个 FreeMemory 节点。返回自定义 kernel 节点。
ge::FastNode *BuildCopyToCustomKernelGraph(ge::ExecuteGraph &graph) {
  auto *const copy = AddNode(graph, "copy", "CopyH2D", kCopyH2DInputNum, 1);
  auto *const consumer = AddNode(graph, "consumer", kCustomConsumerType, 1, 1);
  auto *const free = AddNode(graph, "free", "FreeMemory", 1, 0);
  if ((copy == nullptr) || (consumer == nullptr) || (free == nullptr) || !FeedInputs(graph, copy, kCopyH2DInputNum) ||
      (graph.AddEdge(copy, 0, consumer, 0) == nullptr) || (graph.AddEdge(copy, 0, free, 0) == nullptr)) {
    return nullptr;
  }
  return consumer;
}

// 运行拆分 Pass，把 LaunchH2DCopy 节点到自定义 kernel 节点是否有控制边写入 has_control_edge。
void RunSplitPass(const char *const category, bool &has_control_edge) {
  ge::ExecuteGraph graph("custom_kernel_copy_consumer");
  auto *const consumer = BuildCopyToCustomKernelGraph(graph);
  ASSERT_NE(consumer, nullptr);
  ASSERT_NO_FATAL_FAILURE(MarkCustomKernel(consumer, category));
  bool changed = false;
  ASSERT_EQ(SplitMixedLaunchMemory().Run(&graph, changed), ge::GRAPH_SUCCESS);
  ASSERT_TRUE(changed);
  const auto *const launch_copy = ge::ExecuteGraphUtils::FindFirstNodeMatchType(&graph, "LaunchH2DCopy");
  ASSERT_NE(launch_copy, nullptr);
  has_control_edge = HasControlEdge(launch_copy, consumer);
}

// 构造一个图：一个内存生产者的输出被 FreeMemory 节点释放，一个下发类节点用控制边指向这个释放节点。
// producer_type 和 launch_type 是这两个节点的类型名。返回的三个指针依次是生产者、下发类节点和释放节点。
void BuildLaunchFreeGraph(ge::ExecuteGraph &graph, const char *const producer_type, const char *const launch_type,
                          ge::FastNode *&producer, ge::FastNode *&launch, ge::FastNode *&free) {
  producer = AddNode(graph, "producer", producer_type, 2, 1);
  launch = AddNode(graph, "launch", launch_type, 1, 0);
  free = AddNode(graph, "free", "FreeMemory", 1, 0);
  if ((producer == nullptr) || (launch == nullptr) || (free == nullptr) || !FeedInputs(graph, producer, 2) ||
      !FeedInputs(graph, launch, 1) || (graph.AddEdge(producer, 0, free, 0) == nullptr) ||
      (graph.AddEdge(launch, ge::kControlEdgeIndex, free, ge::kControlEdgeIndex) == nullptr) ||
      !ge::AttrUtils::SetInt(free->GetOpDescBarePtr(), kReleaseResourceIndex, 0)) {
    producer = nullptr;
    launch = nullptr;
    free = nullptr;
  }
}

// 自定义 kernel 在收集执行计划时才注册，图优化阶段查不到它的类别。
// 拆分 Pass 读取节点上的类别属性，为声明了 launch 的自定义 kernel 补上从 LaunchH2DCopy 来的控制边。
TEST(CustomKernelPassesUT, SplitAddsControlEdgeForCustomKernelDeclaringLaunch) {
  ASSERT_EQ(KernelRegistry::GetInstance().FindKernelInfo(kCustomConsumerType), nullptr);
  bool has_control_edge = false;
  ASSERT_NO_FATAL_FAILURE(RunSplitPass("launch", has_control_edge));
  EXPECT_TRUE(has_control_edge);
}

// 拆分 Pass 只依据声明中是否含有 launch，不使用线程优先级选出的类别，也不能识别的类别不影响判断。
TEST(CustomKernelPassesUT, SplitAddsControlEdgeWhenLaunchIsDeclaredWithOtherCategories) {
  for (const auto *const category : {"memory,launch", "launch,launchh"}) {
    SCOPED_TRACE(category);
    bool has_control_edge = false;
    ASSERT_NO_FATAL_FAILURE(RunSplitPass(category, has_control_edge));
    EXPECT_TRUE(has_control_edge);
  }
}

TEST(CustomKernelPassesUT, SplitAddsNoControlEdgeForCustomKernelWithoutLaunch) {
  bool has_control_edge = true;
  ASSERT_NO_FATAL_FAILURE(RunSplitPass("memory", has_control_edge));
  EXPECT_FALSE(has_control_edge);
}

// 自定义 kernel 的类别只决定它执行所在的线程。即使它在注册表中的并发声明值是 launch，
// 也不删除它到 Free 节点的控制边。
TEST(CustomKernelPassesUT, RemoveLaunchFreeEdgeKeepsEdgeFromCustomKernel) {
  ge::ExecuteGraph graph("custom_kernel_launch_to_free");
  ge::FastNode *alloc = nullptr;
  ge::FastNode *launch = nullptr;
  ge::FastNode *free = nullptr;
  ASSERT_NO_FATAL_FAILURE(
      BuildLaunchFreeGraph(graph, "AllocMemory", "LaunchNodeForCustomKernelPassesUT", alloc, launch, free));
  ASSERT_NE(alloc, nullptr);
  ASSERT_NO_FATAL_FAILURE(MarkCustomKernel(launch, "launch"));

  bool changed = false;
  ASSERT_EQ(RemoveLaunchFreeEdge().Run(&graph, changed), ge::GRAPH_SUCCESS);
  EXPECT_FALSE(changed);
  EXPECT_STREQ(free->GetTypePtr(), "FreeMemory");
  EXPECT_TRUE(HasControlEdge(launch, free));
  EXPECT_EQ(graph.GetExtAttr<FreeLaunchRelations>(kFreeLaunchRelationsAttr), nullptr);
}

// 自定义 kernel 的输出可能位于 Host。即使它在注册表中的并发声明值是 memory，也不把它当作内存生产者。
TEST(CustomKernelPassesUT, RemoveLaunchFreeEdgeRejectsCustomKernelAsMemoryProducer) {
  ge::ExecuteGraph graph("custom_kernel_producer_to_free");
  ge::FastNode *producer = nullptr;
  ge::FastNode *launch = nullptr;
  ge::FastNode *free = nullptr;
  ASSERT_NO_FATAL_FAILURE(BuildLaunchFreeGraph(graph, "MemoryNodeForCustomKernelPassesUT",
                                               "LaunchNodeForCustomKernelPassesUT", producer, launch, free));
  ASSERT_NE(producer, nullptr);
  ASSERT_NO_FATAL_FAILURE(MarkCustomKernel(producer, "memory"));

  bool changed = false;
  ASSERT_EQ(RemoveLaunchFreeEdge().Run(&graph, changed), ge::GRAPH_SUCCESS);
  EXPECT_FALSE(changed);
  EXPECT_STREQ(free->GetTypePtr(), "FreeMemory");
  EXPECT_TRUE(HasControlEdge(launch, free));
  EXPECT_EQ(graph.GetExtAttr<FreeLaunchRelations>(kFreeLaunchRelationsAttr), nullptr);
}
}  // namespace
}  // namespace bg
}  // namespace gert
