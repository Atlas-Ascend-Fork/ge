/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */
#include "ge/fusion/match_result.h"
#include "graph/anchor.h"
#include "graph/compute_graph.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/utils/op_type_utils.h"
#include "graph/utils/node_adapter.h"
#include "graph/utils/graph_utils_ex.h"
#include "common/checker.h"

#include "base/common/plugin/ge_make_unique_util.h"
#include "framework/common/framework_types_internal.h"
#include "graph/fusion/pattern_internal.h"

namespace ge {
namespace fusion {
namespace {
// matcher 构造 MatchResult 前通过线程局部上下文传入已构建的 pattern 侧索引；
// 没有上下文（对外直接构造 MatchResult）时按 pattern 最新定义构建。
std::shared_ptr<const PatternSideIndex> GetOrCreatePatternSideIndex(const Pattern &pattern) {
  auto &context = GetPatternMatchContext();
  if ((context.pattern == &pattern) && (context.side_index != nullptr)) {
    return context.side_index;
  }
  return BuildPatternSideIndex(pattern);
}
}  // namespace

class MatchResultImpl {
 public:
  explicit MatchResultImpl(const Pattern *const pattern)
      : pattern_(const_cast<Pattern *>(pattern)),
        side_index_(GetOrCreatePatternSideIndex(*pattern)),
        matched_captured_tensor_(side_index_->GetCapturedSize()) {}
  // 回溯快照拷贝只复制匹配结果容器与共享索引指针——pattern 侧只读索引
  // （输出表/捕获表）与匹配结果无关且 pattern 生命周期内不变，由 matcher 上下文共享，
  // 不再随每次回溯重建与深拷贝。
  MatchResultImpl(const MatchResultImpl &other)
      : pattern_(other.pattern_),
        side_index_(other.side_index_),
        matched_nodes_(other.matched_nodes_),
        pattern_node_2_matched_node_(other.pattern_node_2_matched_node_),
        in_idx_2_out_data_anchor_(other.in_idx_2_out_data_anchor_),
        out_idx_2_out_data_anchor_(other.out_idx_2_out_data_anchor_),
        matched_captured_tensor_(other.matched_captured_tensor_) {}
  MatchResultImpl &operator=(const MatchResultImpl &) = delete;

  NodePtr GetMatchedNode(const NodePtr &pattern_node) const {
    const auto iter = pattern_node_2_matched_node_.find(pattern_node);
    if (iter != pattern_node_2_matched_node_.cend()) {
      return iter->second;
    }
    return nullptr;
  }

  std::vector<NodePtr> GetMatchedNodes() const {
    std::vector<NodePtr> all_target_nodes_except_io;
    for (const auto &p_2_t : pattern_node_2_matched_node_) {
      if (OpTypeUtils::IsDataNode(p_2_t.first->GetTypePtr())) {
        continue;
      }
      all_target_nodes_except_io.emplace_back(p_2_t.second);
    }
    std::sort(
        all_target_nodes_except_io.begin(), all_target_nodes_except_io.end(),
        [](const NodePtr &a, const NodePtr &b) -> bool { return a->GetOpDesc()->GetId() < b->GetOpDesc()->GetId(); });
    return all_target_nodes_except_io;
  }

  Status AppendNodeMatchPair(const NodeIo &p_out_anchor, const NodeIo &t_out_anchor) {
    const auto p_node = NodeAdapter::GNode2Node(p_out_anchor.node);
    const auto t_node = NodeAdapter::GNode2Node(t_out_anchor.node);
    pattern_node_2_matched_node_[p_node] = t_node;
    matched_nodes_.emplace(t_node);
    GELOGD("[MATCH][NODE]%s(%s), Pattern node:%s(%s).", t_node->GetNamePtr(), t_node->GetTypePtr(),
           p_node->GetNamePtr(), p_node->GetTypePtr());
    if (OpTypeUtils::IsDataNode(p_node->GetTypePtr())) {
      int32_t data_index = 0;
      GE_ASSERT_TRUE(AttrUtils::GetInt(p_node->GetOpDesc(), ATTR_NAME_INDEX, data_index));
      GELOGD("[MATCH][NODE] %s(%s) as %d input of match ret.", t_node->GetNamePtr(), t_node->GetTypePtr(), data_index);
      in_idx_2_out_data_anchor_[data_index] = t_out_anchor;
    } else if (side_index_->IsPatternOutput(p_node->GetOutDataAnchor(p_out_anchor.index))) {
      size_t pattern_out_idx = UINT64_MAX;
      GE_ASSERT_SUCCESS(side_index_->GetOutputIdx(p_node->GetOutDataAnchor(p_out_anchor.index), pattern_out_idx));
      out_idx_2_out_data_anchor_[pattern_out_idx] = t_out_anchor;
    }
    GE_ASSERT_SUCCESS(TryCaptureMatchedTensor(p_out_anchor, t_out_anchor));
    return SUCCESS;
  }

  std::string ToString() const {
    std::stringstream ss;
    AscendString pattern_name;
    pattern_->GetGraph().GetName(pattern_name);
    ss << "[PatternName:" << pattern_name.GetString() << "]";
    ss << "[MatchNodesPair]{";
    for (const auto &pnode_2_tnode : pattern_node_2_matched_node_) {
      ss << "{" << pnode_2_tnode.first->GetTypePtr() << ":" << pnode_2_tnode.second->GetNamePtr() << "}";
    }
    ss << "}";
    return ss.str();
  }

  [[nodiscard]] std::unique_ptr<SubgraphBoundary> ToSubgraphBoundary() const {
    std::unique_ptr<SubgraphBoundary> boundary = MakeUnique<SubgraphBoundary>();
    GE_ASSERT_NOTNULL(boundary);
    for (const auto &idx_2_out_anchor : in_idx_2_out_data_anchor_) {
      SubgraphInput subgraph_input;
      const auto producer_output = idx_2_out_anchor.second;
      auto out_data_anchor = NodeAdapter::GNode2Node(producer_output.node)->GetOutDataAnchor(producer_output.index);
      GE_ASSERT_NOTNULL(out_data_anchor);
      for (const auto &peer_in_data_anchor : out_data_anchor->GetPeerInDataAnchors()) {
        const auto peer_in_node = peer_in_data_anchor->GetOwnerNode();
        if (matched_nodes_.count(peer_in_node) > 0) {
          GE_ASSERT_SUCCESS(
              subgraph_input.AddInput({NodeAdapter::Node2GNode(peer_in_node), peer_in_data_anchor->GetIdx()}));
        }
      }
      GE_ASSERT_TRUE(!subgraph_input.GetAllInputs().empty());
      boundary->AddInput(idx_2_out_anchor.first, std::move(subgraph_input));
    }

    for (const auto &idx_2_out_anchor : out_idx_2_out_data_anchor_) {
      SubgraphOutput subgraph_output(idx_2_out_anchor.second);
      const auto subgraph_output_idx = idx_2_out_anchor.first;
      GE_ASSERT_SUCCESS(boundary->AddOutput(subgraph_output_idx, std::move(subgraph_output)));
    }
    return boundary;
  }

  Status GetCapturedTensor(size_t capture_idx, NodeIo &node_output) const {
    GE_ASSERT_TRUE(capture_idx < matched_captured_tensor_.size());
    auto out_data_anchor = matched_captured_tensor_[capture_idx];
    GE_ASSERT_NOTNULL(out_data_anchor);
    node_output = {NodeAdapter::Node2GNode(out_data_anchor->GetOwnerNode()), out_data_anchor->GetIdx()};
    return SUCCESS;
  }

  const Graph &GetPatternGraph() const {
    return pattern_->GetGraph();
  }

 private:
  Status TryCaptureMatchedTensor(const NodeIo &p_node_output, const NodeIo &matched_node_output) {
    const auto pattern_node = NodeAdapter::GNode2Node(p_node_output.node);
    GE_ASSERT_NOTNULL(pattern_node);
    const auto p_out_data_anchor = pattern_node->GetOutDataAnchor(p_node_output.index);
    if (!side_index_->IsCapturedAnchor(p_out_data_anchor)) {
      return SUCCESS;
    }
    const auto captured_index = side_index_->GetCapturedIdx(p_out_data_anchor);
    GE_ASSERT_TRUE(captured_index < matched_captured_tensor_.size());
    const auto matched_node = NodeAdapter::GNode2Node(matched_node_output.node);
    GE_ASSERT_NOTNULL(matched_node);
    const auto matched_out_data_anchor = matched_node->GetOutDataAnchor(matched_node_output.index);
    matched_captured_tensor_[captured_index] = matched_out_data_anchor;
    GELOGD("[MATCH][CAPTURED]Found captured tensor [%s][%s]output[%d], capture index: %zu.", matched_node->GetNamePtr(),
           matched_node->GetTypePtr(), matched_out_data_anchor->GetIdx(), captured_index);
    return SUCCESS;
  }

  Pattern *pattern_;
  std::shared_ptr<const PatternSideIndex> side_index_;  // pattern 侧只读索引（共享，拷贝仅计数+1）

  std::set<NodePtr> matched_nodes_;
  std::map<NodePtr, NodePtr> pattern_node_2_matched_node_;
  std::map<size_t, NodeIo> in_idx_2_out_data_anchor_;   // match ret的input边界
  std::map<size_t, NodeIo> out_idx_2_out_data_anchor_;  // match ret的output边界
  std::vector<OutDataAnchorPtr> matched_captured_tensor_;
};

MatchResult::MatchResult(const Pattern *pattern) {
  impl_ = MakeUnique<MatchResultImpl>(pattern);
}

Status MatchResult::GetMatchedNode(const GNode &pattern_node, GNode &matched_node) const {
  GE_ASSERT_NOTNULL(impl_, "Match result is invalid, impl_ is null.");
  auto p_node = NodeAdapter::GNode2Node(pattern_node);
  AscendString pattern_node_name, pattern_node_type;
  pattern_node.GetName(pattern_node_name);
  pattern_node.GetType(pattern_node_type);
  GE_ASSERT_NOTNULL(p_node, "Failed to get node of Gnode %s[%s]", pattern_node_name.GetString(),
                    pattern_node_type.GetString());

  auto m_node_ptr = impl_->GetMatchedNode(p_node);
  if (m_node_ptr == nullptr) {
    // this func may used as check func, so this condition cannot considered as an error
    GELOGD("Failed to get matched node of pattern node %s[%s]", pattern_node_name.GetString(),
           pattern_node_type.GetString());
    return FAILED;
  }
  GE_ASSERT_NOTNULL(m_node_ptr, "Failed to get matched node of pattern node %s[%s]", pattern_node_name.GetString(),
                    pattern_node_type.GetString());
  matched_node = NodeAdapter::Node2GNode(m_node_ptr);
  return SUCCESS;
}

std::vector<GNode> MatchResult::GetMatchedNodes() const {
  std::vector<GNode> matched_nodes;
  if (impl_ == nullptr) {
    return matched_nodes;
  }
  for (const auto &node : impl_->GetMatchedNodes()) {
    matched_nodes.emplace_back(NodeAdapter::Node2GNode(node));
  }
  return matched_nodes;
}

Status MatchResult::AppendNodeMatchPair(const NodeIo &pattern_node_out_tensor, const NodeIo &target_node_out_tensor) {
  return (impl_ != nullptr) ? impl_->AppendNodeMatchPair(pattern_node_out_tensor, target_node_out_tensor) : FAILED;
}

AscendString MatchResult::ToAscendString() const {
  return (impl_ != nullptr) ? AscendString(impl_->ToString().c_str())
                            : "MatchResult is not valid because of it was not fully constructed.";
}

MatchResult::MatchResult(const MatchResult &other) noexcept {
  if (other.impl_ != nullptr) {
    impl_ = MakeUnique<MatchResultImpl>(*other.impl_);
  }
}

MatchResult &MatchResult::operator=(const MatchResult &other) noexcept {
  if (this != &other) {
    impl_ = (other.impl_ != nullptr) ? MakeUnique<MatchResultImpl>(*other.impl_) : nullptr;
  }
  return *this;
}

MatchResult::MatchResult(MatchResult &&other) noexcept : impl_(std::move(other.impl_)) {}

MatchResult &MatchResult::operator=(MatchResult &&other) noexcept {
  if (this != &other) {
    impl_ = std::move(other.impl_);
  }
  return *this;
}

std::unique_ptr<SubgraphBoundary> MatchResult::ToSubgraphBoundary() const {
  GE_ASSERT_NOTNULL(impl_);
  return impl_->ToSubgraphBoundary();
}

Status MatchResult::GetCapturedTensor(size_t captured_idx, NodeIo &node_output) const {
  GE_ASSERT_NOTNULL(impl_);
  return impl_->GetCapturedTensor(captured_idx, node_output);
}

const Graph &MatchResult::GetPatternGraph() const {
  if (impl_ == nullptr) {
    static Graph invalid_graph("invalid_pattern_graph");
    return invalid_graph;
  }
  return impl_->GetPatternGraph();
}

MatchResult::~MatchResult() = default;
}  // namespace fusion
}  // namespace ge
