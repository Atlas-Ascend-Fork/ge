/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#include "graph/passes/feature/auto_fuse_pass.h"

#include "op_desc_utils.h"
#include "graph/optimize/symbolic/infer_symbolic_shape/symbolic_shape_inference.h"
#include "graph/optimize/symbolic/codegen/guard_codegen.h"
#include "common/checker.h"
#include "common/ge_inner_attrs.h"
#include "ge_common/ge_api_error_codes.h"
#include "graph/debug/ge_attr_define.h"
#include "graph/ge_context.h"
#include "graph/utils/graph_utils.h"
#include "graph/utils/op_type_utils.h"
#include "graph/attribute_group/attr_group_symbolic_desc.h"
#include "graph/attribute_group/attr_group_shape_env.h"
#include "graph/utils/node_utils.h"
#include "autofuse_frame/autofuse_frames.h"
#include "mmpa/mmpa_api.h"
#include "graph/optimize/symbolic/shape_env_guarder.h"
#include "common/compile_profiling/ge_trace_wrapper.h"
#include "common/plugin/ge_make_unique_util.h"
#include "graph/passes/base_pass.h"
#include "graph/partition/optimizer/hostcpu_engine_update_pass.h"
#include "algebraic_simplification_pass.h"
#include "graph/passes/standard_optimize/prune_pass.h"
#include "graph/passes/standard_optimize/constant_folding/constant_folding_pass.h"
#include "graph/optimize/autofuse/autofuse/pattern_fusion/pattern_fusion.h"

namespace ge {
namespace {
// 自动融合内部属性：生命周期与本次融合一致，任何提前返回都必须回收，避免残留在常驻图对象上。
void ClearAutofuseInnerAttrs(const ComputeGraphPtr &graph) {
  for (const auto &node : graph->GetAllNodes()) {
    const auto op_desc = (node == nullptr) ? nullptr : node->GetOpDesc();
    if (op_desc == nullptr) {
      continue;
    }
    (void)op_desc->DelAttr(kAttrAutofuseSkipLoweringForHostExec);
    (void)op_desc->DelAttr(kAttrAutofuseDisableScope);
    (void)op_desc->DelAttr(kAttrAutofuseDisableLifting);
  }
}
// 标记ascbc node的引擎为AiCoreEngine
Status MarkEngineAttrForAutofuseNode(const ComputeGraphPtr &graph) {
  for (const auto &node : graph->GetDirectNode()) {
    const auto op_desc = node->GetOpDesc();
    GE_ASSERT_NOTNULL(op_desc);
    if (OpTypeUtils::IsAutofuseNode(op_desc)) {
      op_desc->SetOpEngineName(kEngineNameAiCore);
      op_desc->SetOpKernelLibName(kEngineNameAiCore);
      // AscBacendOp复用Tbe流程，设置ImplyType为TVM
      AttrUtils::SetInt(op_desc, ATTR_NAME_IMPLY_TYPE, static_cast<int32_t>(domi::ImplyType::TVM));
      (void)ge::AttrUtils::SetStr(op_desc, ge::kAttrLowingFunc, "kAutoFuseLoweringFunc");
    }
  }
  return SUCCESS;
}
class AutofuseCounter : public Counter {
 public:
  AutofuseCounter() = default;
  ~AutofuseCounter() override = default;
  int64_t NextId() override {
    return unique_id_.fetch_add(1);
  }

 private:
  std::atomic<int64_t> unique_id_{0L};
};
}  // namespace

// 把只读取 shape 的算子（GatherShapes / Shape）的输入 desc dtype 对齐到生产者输出 dtype。
// 目的：GatherShapes 仅用输入的 shape、不消费数据；若其输入 desc 声明为 FLOAT 而生产者是 BF16，
// GE 在 FeInsertTransNode 阶段会为此插入 BF16->FLOAT 的 Cast（纯浪费）。
Status AlignShapeOnlyOpInputDtype(const ComputeGraphPtr &graph, uint32_t &changed) {
  GE_ASSERT_NOTNULL(graph);
  for (const auto &node : graph->GetAllNodes()) {
    GE_ASSERT_NOTNULL(node);
    const auto op_desc = node->GetOpDesc();
    GE_ASSERT_NOTNULL(op_desc);
    const auto &type = op_desc->GetType();
    if ((type != "GatherShapes") && (type != "Shape")) {
      continue;
    }
    for (const auto &in_anchor : node->GetAllInDataAnchors()) {
      if ((in_anchor == nullptr) || (in_anchor->GetPeerOutAnchor() == nullptr)) {
        continue;
      }
      const auto peer = in_anchor->GetPeerOutAnchor();
      const auto peer_desc = peer->GetOwnerNode()->GetOpDesc();
      GE_ASSERT_NOTNULL(peer_desc);
      const auto peer_dtype = peer_desc->GetOutputDesc(peer->GetIdx()).GetDataType();
      const auto in_desc = op_desc->MutableInputDesc(static_cast<uint32_t>(in_anchor->GetIdx()));
      if ((in_desc == nullptr) || (in_desc->GetDataType() == peer_dtype)) {
        continue;
      }
      in_desc->SetDataType(peer_dtype);
      ++changed;
    }
  }
  return SUCCESS;
}

Status AutoFusePass::Run(ComputeGraphPtr graph) {
  const char *kSuffix = (graph->GetParentGraph() != nullptr) ? "_Subgraph" : "";
  GE_DUMP(graph, std::string("AutoFuser_BeforeAutoFuse") + kSuffix);
  GE_TRACE_START(PreProcess);
  GE_ASSERT_SUCCESS(PreProcess(graph));
  GE_COMPILE_TRACE_TIMESTAMP_END(PreProcess, ("AutoFusePass::PreProcess::" + graph->GetName()).c_str());
  SymbolicShapeInference symbolic_shape_inference;
  GE_TRACE_START(Infer);
  GE_ASSERT_SUCCESS(symbolic_shape_inference.Infer(graph));
  GE_COMPILE_TRACE_TIMESTAMP_END(Infer, ("SymbolicShapeInference::Infer::" + graph->GetName()).c_str());
  GE_DUMP(graph, std::string("AutoFuser_AfterPreprocess") + kSuffix);

  auto root_graph = ge::GraphUtils::FindRootGraph(graph);
  GE_ASSERT_NOTNULL(root_graph);
  // 设置context
  ShapeEnvGuarder guarder(root_graph->GetAttrsGroup<ShapeEnvAttr>());
  {
    // 内部属性（含采集打标）的生命周期与本次自动融合一致，任何提前返回都必须回收。
    GE_MAKE_GUARD(clear_autofuse_inner_attrs, [&graph]() { ClearAutofuseInnerAttrs(graph); });

    // 融合前先收集并给将被下沉到 host 执行的节点打内部标记：小值链（如 shape 值张量上的 Slice/ConcatD）
    // 不参与自动融合。否则这些值会被融合进设备核，运行期需要同步回读到 host 供下游消费，引入跨设备同步。
    // 不新增开关：收集复用 HostcpuEngineUpdatePass 的既有使能开关，host 下沉关闭时结果为空。
    std::vector<NodePtr> host_exec_nodes;
    HostcpuEngineUpdatePass::CollectHostExecNodesBeforeEngineAssign(graph, host_exec_nodes);
    auto autofuse_counter = MakeUnique<AutofuseCounter>();
    GE_ASSERT_NOTNULL(autofuse_counter);
    GE_ASSERT_SUCCESS(LoweringAndCanFuseWithCounter(graph, autofuse_counter.get()));
    // 把只读 shape 的算子（GatherShapes/Shape）的输入 dtype 对齐到生产者，
    // 避免 GE 在 FeInsertTransNode 阶段为其插入 BF16->FLOAT 的 Cast（GatherShapes 只取 shape，不消费数据）。
    uint32_t shapeop_changed = 0U;
    GE_ASSERT_SUCCESS(AlignShapeOnlyOpInputDtype(graph, shapeop_changed));
    GELOGI("[AutoFuseOpt] align shape-op input dtype: %u", shapeop_changed);
    GE_ASSERT_SUCCESS(MarkEngineAttrForAutofuseNode(graph));
  }
  GE_DUMP(graph, std::string("AutoFuser_AfterAllFuse") + kSuffix);
  return SUCCESS;
}

Status AutoFusePass::PreProcess(const ComputeGraphPtr &graph) {
  // 代数简化
  GE_ASSERT_SUCCESS(AlgebraicSimplificationPass::Run(graph));
  // 在符号化推导之前执行的 PatternFusion Pass，不需要符号化信息
  GraphPasses graph_passes;
  graph_passes.prune_graph_func = [](const ComputeGraphPtr &graph) -> Status { return PrunePass().Run(graph); };
  graph_passes.constant_folding_func = [](NodePtr &node) -> Status { return ConstantFoldingPass().Run(node); };
  GE_ASSERT_SUCCESS(ge::PatternFusion::RunEarlyPasses(graph, graph_passes));
  return SUCCESS;
}

REG_PASS_OPTION("AutoFusePass").LEVELS(OoLevel::kO3);
}  // namespace ge
