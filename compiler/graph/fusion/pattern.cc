/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include "ge/fusion/pattern.h"
#include "base/common/plugin/ge_make_unique_util.h"
#include "graph/ir_definitions_recover.h"
#include "graph/anchor.h"
#include "graph/compute_graph.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/utils/node_adapter.h"
#include "graph/fusion/pattern_internal.h"
#include "framework/common/debug/ge_log.h"
#include "framework/common/framework_types_internal.h"
#include "common/checker.h"
namespace ge {
namespace fusion {
class PatternImpl {
 public:
  explicit PatternImpl(Graph &&pattern_graph) : graph_(pattern_graph) {}

  const Graph &GetGraph() const {
    return graph_;
  }

  void CaptureTensor(const NodeIo &node_output) {
    GELOGD("[CAPTURE] %s[%s] output: %ld for pattern.", NodeAdapter::GNode2Node(node_output.node)->GetNamePtr(),
           NodeAdapter::GNode2Node(node_output.node)->GetTypePtr(), node_output.index);
    captured_node_outputs_.emplace_back(node_output);
  }

  std::vector<NodeIo> GetCapturedTensors() const {
    return captured_node_outputs_;
  }

 private:
  Graph graph_;
  std::vector<NodeIo> captured_node_outputs_;
};

Pattern::Pattern(Graph &&pattern_graph) {
  impl_ = ge::MakeUnique<PatternImpl>(std::move(pattern_graph));
}

Pattern::~Pattern() = default;

const Graph &Pattern::GetGraph() const {
  if (impl_ == nullptr) {
    static Graph invalid_graph("invalid_graph");
    return invalid_graph;
  }
  return impl_->GetGraph();
}

Pattern &Pattern::CaptureTensor(const NodeIo &node_output) {
  if (impl_ != nullptr) {
    impl_->CaptureTensor(node_output);
  }
  return *this;
}

Status Pattern::GetCapturedTensors(std::vector<NodeIo> &node_outputs) const {
  GE_ASSERT_NOTNULL(impl_);
  node_outputs = impl_->GetCapturedTensors();
  return SUCCESS;
}

// ==================== pattern 侧只读索引注册表 ====================
class PatternSideIndexBuilder {
 public:
  static std::shared_ptr<PatternSideIndex> Build(const Graph &pattern_graph,
                                                 const std::vector<NodeIo> &captured_tensors) {
    auto index = std::make_shared<PatternSideIndex>();
    CollectPatternOutput(pattern_graph, *index);
    CollectPatternCaptured(captured_tensors, *index);
    return index;
  }

 private:
  static void CollectPatternOutput(const Graph &pattern_graph, PatternSideIndex &index) {
    const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern_graph);
    if (pattern_compute_graph == nullptr) {
      return;
    }
    const auto netoutput = pattern_compute_graph->FindFirstNodeMatchType(NETOUTPUT);
    if (netoutput == nullptr) {
      return;
    }
    for (size_t output_idx = 0U; output_idx < netoutput->GetAllInDataAnchorsSize(); ++output_idx) {
      const auto peer_out_anchor = netoutput->GetInDataAnchor(static_cast<int32_t>(output_idx))->GetPeerOutAnchor();
      if (peer_out_anchor == nullptr) {
        continue;
      }
      index.out_data_anchor_2_out_idx_[peer_out_anchor] = output_idx;
      index.output_nodes_.emplace(peer_out_anchor->GetOwnerNode());
      index.output_anchors_[peer_out_anchor->GetOwnerNode()].emplace(static_cast<size_t>(peer_out_anchor->GetIdx()));
    }
  }

  static void CollectPatternCaptured(const std::vector<NodeIo> &captured_tensors, PatternSideIndex &index) {
    size_t captured_index = 0U;
    for (const auto &node_output : captured_tensors) {
      const auto node = NodeAdapter::GNode2Node(node_output.node);
      if (node != nullptr) {
        const auto out_data_anchor = node->GetOutDataAnchor(static_cast<int32_t>(node_output.index));
        index.pattern_captured_set_.emplace(out_data_anchor);
        index.pattern_captured_tensor_2_idx_[out_data_anchor] = captured_index;
      }
      captured_index++;
    }
    index.captured_size_ = captured_index;
  }
};

std::shared_ptr<const PatternSideIndex> BuildPatternSideIndex(const Pattern &pattern) {
  std::vector<NodeIo> captured_tensors;
  if (pattern.GetCapturedTensors(captured_tensors) != SUCCESS) {
    GELOGE(FAILED, "Failed to get captured tensors from pattern.");
    return nullptr;
  }
  return PatternSideIndexBuilder::Build(pattern.GetGraph(), captured_tensors);
}

Status SortPatternGraph(const Pattern &pattern) {
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern.GetGraph());
  if (pattern_compute_graph == nullptr) {
    GELOGE(FAILED, "Failed to get compute graph from pattern, topo sort skipped.");
    return FAILED;
  }
  GE_ASSERT_SUCCESS(pattern_compute_graph->TopologicalSorting(),
                    "Failed to topo sort on pattern[%s], please check if there is a cycle in the pattern graph.",
                    pattern_compute_graph->GetName().c_str());
  return SUCCESS;
}

Status RecoverPatternIrDefinitions(const Pattern &pattern) {
  const auto pattern_compute_graph = GraphUtilsEx::GetComputeGraph(pattern.GetGraph());
  GE_ASSERT_NOTNULL(pattern_compute_graph);
  // pattern 可能被多个编译线程共享，IR 定义恢复必须在匹配前完成一次；
  // 此后匹配阶段只读 pattern 侧 OpDesc，不再并发写入。
  for (const auto &node : pattern_compute_graph->GetDirectNode()) {
    if ((node == nullptr) || (node->GetOpDesc() == nullptr)) {
      continue;
    }
    GE_ASSERT_GRAPH_SUCCESS(RecoverOpDescIrDefinition(node->GetOpDesc()));
  }
  return SUCCESS;
}

PatternMatchContext &GetPatternMatchContext() {
  static thread_local PatternMatchContext context;
  return context;
}
}  // namespace fusion
}  // namespace ge
