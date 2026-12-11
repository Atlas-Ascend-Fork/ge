/**
 * Copyright (c) 2025 Huawei Technologies Co., Ltd.
 * This program is free software, you can redistribute it and/or modify it under the terms and conditions of
 * CANN Open Software License Agreement Version 2.0 (the "License").
 * Please refer to the License for details. You may not use this file except in compliance with the License.
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
 * INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
 * See LICENSE in the root of the software repository for the full text of the License.
 */

#ifndef GE_TESTS_AUTOFUSE_LOWERING_AND_CANFUSE_TEST_UTILS_H_
#define GE_TESTS_AUTOFUSE_LOWERING_AND_CANFUSE_TEST_UTILS_H_

#include <gtest/gtest.h>
#include <memory>
#include <string>
#include "all_ops_cpp.h"
#include "esb_graph.h"
#include "graph/utils/graph_utils_ex.h"
#include "graph/attribute_group/attr_group_shape_env.h"
#include "lowering/asc_ir_lowerer.h"
#include "can_fuse/fusion_strategy_solver.h"
#include "can_fuse/backend/fusion_decider_registry.h"
#include "can_fuse/backend/asc_backend_fusion_decider.h"
#include "post_process/asc_backend_post_processor.h"
#include "post_process/pass/cube_fixpip_pass.h"
#include "post_process/scheduler_adapter/adaption_fallback_load.h"
#include "fusion/autofuse_attrs.h"
#include "utils/auto_fuse_config.h"

namespace ge {
namespace autofuse_test {
using namespace autofuse;

inline uint8_t AscSubgraphNodeCount(const NodePtr &AscNode, const std::string &node_type) {
  const auto attr = AscNode->GetOpDesc()->GetAttrsGroup<ge::AutoFuseAttrs>();
  uint8_t count = 0;
  for (const auto &node : attr->GetAscGraph()->GetAllNodes()) {
    if (node->GetType() == node_type) {
      count++;
    }
  }
  return count;
}

inline void SetFp16TensorDescs(const ComputeGraphPtr &graph) {
  // Preserve the INT64 reshape shape while testing FP16 data tensors.
  for (const auto &node : graph->GetDirectNode()) {
    const auto op = node->GetOpDesc();
    for (size_t i = 0U; i < op->GetInputsSize(); ++i) {
      const auto desc = op->MutableInputDesc(i);
      if (desc != nullptr && desc->GetDataType() == DT_FLOAT) {
        desc->SetDataType(DT_FLOAT16);
      }
    }
    for (size_t i = 0U; i < op->GetOutputsSize(); ++i) {
      const auto desc = op->MutableOutputDesc(i);
      if (desc != nullptr && desc->GetDataType() == DT_FLOAT) {
        desc->SetDataType(DT_FLOAT16);
      }
    }
  }
}

inline ComputeGraphPtr BuildRankOneBiasGraph(std::unique_ptr<es::Graph> &es_graph, bool dynamic, bool remove_m) {
  const auto extent = dynamic ? "dynamic_extent" : "256";
  es_graph = std::make_unique<es::Graph>("rank_one_bias");
  auto a = es_graph->CreateInput(0, "a", nullptr);
  a.SetSymbolShape({remove_m ? "1" : extent, "512"});
  auto b = es_graph->CreateInput(1, "b", nullptr);
  b.SetSymbolShape({"512", remove_m ? extent : "1"});
  auto bias = es_graph->CreateInput(2, "bias", nullptr);
  bias.SetSymbolShape({"1"});
  auto matmul = es::MatMulV3(a, b);
  matmul.SetSymbolShape({remove_m ? "1" : extent, remove_m ? extent : "1"});
  auto shape = es_graph->CreateVector({dynamic ? -1 : 256});
  auto reshape = es::Reshape(matmul, shape);
  reshape.SetSymbolShape({extent});
  auto abs = es::Abs(reshape);
  abs.SetSymbolShape({extent});
  auto add = es::Add(abs, bias);
  add.SetSymbolShape({extent});
  es_graph->SetOutput(add, 0);
  auto graph = es_graph->Build();
  auto cg = GraphUtilsEx::GetComputeGraph(*graph);
  SetFp16TensorDescs(cg);
  return cg;
}

inline ComputeGraphPtr BuildBmmBroadcastSqueezeGraph(std::unique_ptr<es::Graph> &es_graph, bool output_broadcast) {
  es_graph = std::make_unique<es::Graph>("bmm_broadcast_squeeze");
  auto a = es_graph->CreateInput(0, "a", nullptr);
  a.SetSymbolShape({"2", "1", "32"});
  auto b = es_graph->CreateInput(1, "b", nullptr);
  b.SetSymbolShape({"2", "32", output_broadcast ? "1" : "13"});
  auto mm = es::BatchMatMulV3(a, b);
  mm.SetSymbolShape({"2", "1", output_broadcast ? "1" : "13"});
  auto view = mm;
  if (output_broadcast) {
    view = es::BroadcastTo(mm, es_graph->CreateVector({2, 1, 13}));
    view.SetSymbolShape({"2", "1", "13"});
  }
  auto squeeze = es::Squeeze(view, {1});
  squeeze.SetSymbolShape({"2", "13"});
  auto abs = es::Abs(squeeze);
  abs.SetSymbolShape({"2", "13"});
  es_graph->SetOutput(abs, 0);
  auto cg = GraphUtilsEx::GetComputeGraph(*es_graph->Build());
  SetFp16TensorDescs(cg);
  return cg;
}

inline ComputeGraphPtr BuildMmMulExpandDimsGraph(std::unique_ptr<es::Graph> &es_graph, bool output_broadcast) {
  es_graph = std::make_unique<es::Graph>("mm_mul_expand_dims");
  auto a = es_graph->CreateInput(0, "a", nullptr);
  a.SetSymbolShape({"5", "32"});
  auto b = es_graph->CreateInput(1, "b", nullptr);
  b.SetSymbolShape({"32", output_broadcast ? "1" : "7"});
  auto w = es_graph->CreateInput(2, "w", nullptr);
  w.SetSymbolShape({"1", "7"});
  auto mm = es::MatMulV3(a, b);
  mm.SetSymbolShape({"5", output_broadcast ? "1" : "7"});
  auto mul = es::Mul(mm, w);
  mul.SetSymbolShape({"5", "7"});
  auto expand = es::ExpandDims(mul, es_graph->CreateVector({1}));
  expand.SetSymbolShape({"5", "1", "7"});
  auto abs = es::Abs(expand);
  abs.SetSymbolShape({"5", "1", "7"});
  auto add = es::Add(abs, es_graph->CreateScalar(0.25F));
  add.SetSymbolShape({"5", "1", "7"});
  es_graph->SetOutput(add, 0);
  auto cg = GraphUtilsEx::GetComputeGraph(*es_graph->Build());
  SetFp16TensorDescs(cg);
  return cg;
}

inline void CheckReshapeBiasFusion(const ComputeGraphPtr &cg, size_t expected_fused_cubes,
                                   std::unique_ptr<ShapeEnvAttr> &shape_env) {
  SetCurShapeEnvContext(nullptr);
  AutoFuseConfig::MutableLoweringConfig().experimental_lowering_matmul = true;
  shape_env = std::make_unique<ShapeEnvAttr>(ShapeEnvSetting(false, DynamicMode::kDynamic));
  SetCurShapeEnvContext(shape_env.get());
  AscIrLowerer lowerer;
  ASSERT_EQ(lowerer.Lowering(cg), GRAPH_SUCCESS);
  ASSERT_EQ(asc_adapt::GeFallback(cg), GRAPH_SUCCESS);
  FusionDeciderRegistry::Instance().Register(std::unique_ptr<FusionDecider>(new AscBackendFusionDecider()));
  FusionStrategySolver solver;
  ASSERT_EQ(solver.Fuse(cg), SUCCESS);
  ASSERT_EQ(lowerer.Lifting(cg), GRAPH_SUCCESS);
  ASSERT_EQ(AscBackendPostProcessor().Do(cg), SUCCESS);
  CubeFixpipPass cube_fixpip_pass;
  ASSERT_EQ(cube_fixpip_pass.Run(cg), SUCCESS);
  size_t fused_cube_count = 0U;
  size_t standalone_cube_count = 0U;
  for (const auto &node : cg->GetDirectNode()) {
    if (node->GetType() == kAscBackendType) {
      fused_cube_count += AscSubgraphNodeCount(node, "MatMul");
      fused_cube_count += AscSubgraphNodeCount(node, "BatchMatMul");
    }
    standalone_cube_count += node->GetType() == "MatMulV3" || node->GetType() == "BatchMatMulV3" ? 1U : 0U;
  }
  EXPECT_EQ(fused_cube_count, expected_fused_cubes);
  EXPECT_EQ(standalone_cube_count, 1U - expected_fused_cubes);
  SetCurShapeEnvContext(nullptr);
}

inline void CheckAuxiliaryBranchFusion(const ComputeGraphPtr &cg, bool mm_enabled) {
  AscIrLowerer lowerer;
  ASSERT_EQ(lowerer.Lowering(cg), GRAPH_SUCCESS);
  ASSERT_EQ(asc_adapt::GeFallback(cg), GRAPH_SUCCESS);
  FusionStrategySolver solver;
  FusionDeciderRegistry::Instance().Register(std::unique_ptr<FusionDecider>(new AscBackendFusionDecider()));
  ASSERT_EQ(solver.Fuse(cg), SUCCESS);
  ASSERT_EQ(lowerer.Lifting(cg), GRAPH_SUCCESS);
  ASSERT_EQ(AscBackendPostProcessor().Do(cg), SUCCESS);
  size_t cube_groups = 0;
  size_t side_nodes = 0;
  for (const auto &node : cg->GetAllNodes()) {
    const auto attr = node->GetOpDesc()->GetAttrsGroup<AutoFuseAttrs>();
    if (attr == nullptr || attr->GetAscGraph() == nullptr) {
      continue;
    }
    cube_groups += attr->HasFuseType(loop::FuseType::kCube) ? 1U : 0U;
    for (const auto &inner : attr->GetAscGraph()->GetAllNodes()) {
      if (inner->GetType() == "Exp" || inner->GetType() == "Div") {
        ++side_nodes;
        EXPECT_EQ(inner->GetOpDesc()->GetOutputDesc(0).GetDataType(), DT_FLOAT);
      }
    }
  }
  EXPECT_EQ(cube_groups, mm_enabled ? 1U : 0U);
  EXPECT_EQ(side_nodes, 2U);
}

}  // namespace autofuse_test
}  // namespace ge

#endif  // GE_TESTS_AUTOFUSE_LOWERING_AND_CANFUSE_TEST_UTILS_H_
