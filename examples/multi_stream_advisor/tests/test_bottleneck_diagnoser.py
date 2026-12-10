#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ----------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software; you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------

"""Tests for sideline 9-category bottleneck diagnoser & post-verify mismatch analysis."""

import tempfile
import unittest
from pathlib import Path

from ge_ms_advisor.analysis import (
    DiscoveredGraphBundle,
    compute_dag_metrics,
    diagnose_graph_bottlenecks,
    diagnose_post_verify_mismatch,
)
from ge_ms_advisor.parsers import GeEdge, GeGraph, GeNode, SocSpec, parse_profiling_csv
from ge_ms_advisor.reporting import render_markdown_report


class TestBottleneckAndMismatch(unittest.TestCase):
    def setUp(self):
        self.soc = SocSpec("Ascend910B2", 24, 48, "test")

    def test_bottleneck_rules_static_and_dynamic(self):
        # Construct a rich graph triggering multiple rules simultaneously
        nodes = [
            GeNode("in0", "Data"),
            GeNode("heavy_mm", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode(
                "hccl_ar", "HcomAllReduce", attrs={"_cube_vector_core_type": "UNKNOWN"}
            ),
            GeNode("td_0", "TransData", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("t1", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("t2", "Mul", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("t3", "Relu", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("t4", "Sub", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("branch_b", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("pcall_0", "PartitionedCall", subgraph_names=["sub_0"]),
            GeNode("pcall_1", "PartitionedCall", subgraph_names=["sub_1"]),
        ]
        edges = [
            GeEdge("in0", 0, "heavy_mm", 0),
            GeEdge("heavy_mm", 0, "td_0", 0),
            GeEdge("td_0", 0, "t1", 0),
            GeEdge("t1", 0, "t2", 0),
            GeEdge("t2", 0, "t3", 0),
            GeEdge("t3", 0, "t4", 0),
            GeEdge("in0", 0, "branch_b", 0),
            # Control edge locking branch_b after heavy_mm
            GeEdge("heavy_mm", -1, "branch_b", -1, is_control=True),
            GeEdge("branch_b", 0, "hccl_ar", 0),
            GeEdge("t4", 0, "hccl_ar", 1),
        ]
        g = GeGraph(
            name="ComplexDynGraph",
            nodes=nodes,
            edges=edges,
            stage_name="ComputeGraphBeforeLowering",
        )
        exec_g = GeGraph(
            name="ComplexDynGraph_Exec",
            nodes=[GeNode(f"inf_{i}", "InferShape") for i in range(6)]
            + [GeNode(f"til_{i}", "Tiling") for i in range(6)],
            stage_name="ExecuteGraphAfterSplit",
        )
        bundle = DiscoveredGraphBundle(
            graph_name="ComplexDynGraph",
            is_dynamic=True,
            dynamic_reasons=["dynamic_stage:ExecuteGraphAfterSplit"],
            primary_graph=g,
            subgraphs=[GeGraph(name="sub_0"), GeGraph(name="sub_1")],
            execute_graph_after_split=exec_g,
        )

        csv_text = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num,aic_mte2_ratio,aiv_mte2_ratio\n"
            "1,0,heavy_mm,MatMul,AI_CORE,100,200.0,24,0,0.8,\n"
            "1,0,hccl_ar,HcomAllReduce,HCCL,300,120.0,1,0,,\n"
            "1,0,td_0,TransData,AI_VECTOR_CORE,420,60.0,16,0,,0.8\n"
            "1,0,t1,Add,AI_VECTOR_CORE,500,9.0,8,0,,0.6\n"
            "1,0,t2,Mul,AI_VECTOR_CORE,510,9.0,8,0,,0.6\n"
            "1,0,t3,Relu,AI_VECTOR_CORE,520,9.0,8,0,,0.6\n"
            "1,0,t4,Sub,AI_VECTOR_CORE,530,9.0,8,0,,0.6\n"
            "1,0,branch_b,MatMul,AI_CORE,700,260.0,24,0,0.75,\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "op_summary.csv"
            p.write_text(csv_text, encoding="utf-8")
            ds = parse_profiling_csv(p, drop_first=0)
            metrics = compute_dag_metrics(g, ds, self.soc)
            findings = diagnose_graph_bottlenecks(bundle, metrics, ds, self.soc)
            cats = {f.category for f in findings}
            self.assertIn("CRITICAL_PATH_HEAVY_OP", cats)
            self.assertIn("CONTROL_DEP_OR_SERIAL_LOCK", cats)
            self.assertIn("TINY_OP_FRAGMENTATION", cats)
            self.assertIn("REDUNDANT_DATA_MOVEMENT", cats)
            self.assertIn("CORE_OR_BANDWIDTH_CONTENTION", cats)
            self.assertIn("OP_JITTER_OR_HOST_BUBBLE", cats)
            self.assertIn("HCCL_CRITICAL_PATH_BLOCK", cats)
            self.assertIn("DYNAMIC_PARTITION_FRAGMENTATION", cats)
            self.assertIn("DYNAMIC_RT2_HOST_OVERHEAD", cats)

    def test_post_verify_mismatch_fake_parallel_and_contention(self):
        base_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num\n"
            "1,0,op_a,MatMul,AI_CORE,100,100.0,16,0\n"
            "1,0,op_b,MatMul,AI_CORE,200,100.0,16,0\n"
        )
        # Case 1: Fake parallel (2 streams but non-overlapping intervals!)
        fake_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num\n"
            "1,0,op_a,MatMul,AI_CORE,100,100.0,16,0\n"
            "1,1,op_b,MatMul,AI_CORE,210,100.0,16,0\n"
        )
        # Case 2: True parallel (100% overlap) with benign core-sharing inflation (net 1.33x gain)
        benign_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num\n"
            "1,0,op_a,MatMul,AI_CORE,100,150.0,16,0\n"
            "1,1,op_b,MatMul,AI_CORE,100,150.0,16,0\n"
        )
        # Case 3: True parallel (100% overlap) with severe contention wiping out speedup (0.95x)
        contention_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num\n"
            "1,0,op_a,MatMul,AI_CORE,100,210.0,16,0\n"
            "1,1,op_b,MatMul,AI_CORE,100,210.0,16,0\n"
        )
        # Case 4: True parallel with tiny side-stream workload & no op inflation -> LOW_SIDE_STREAM_COVERAGE
        low_side_base_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num\n"
            "1,0,big_op,MatMul,AI_CORE,100,180.0,16,0\n"
            "1,0,tiny_side,Add,AI_VECTOR_CORE,280,20.0,8,0\n"
        )
        low_side_cand_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num\n"
            "1,0,big_op,MatMul,AI_CORE,100,180.0,16,0\n"
            "1,1,tiny_side,Add,AI_VECTOR_CORE,110,20.0,8,0\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            bp = Path(tmp) / "base.csv"
            fp = Path(tmp) / "fake.csv"
            bnp = Path(tmp) / "benign.csv"
            cp = Path(tmp) / "cont.csv"
            lsbp = Path(tmp) / "ls_base.csv"
            lscp = Path(tmp) / "ls_cand.csv"
            bp.write_text(base_csv, encoding="utf-8")
            fp.write_text(fake_csv, encoding="utf-8")
            bnp.write_text(benign_csv, encoding="utf-8")
            cp.write_text(contention_csv, encoding="utf-8")
            lsbp.write_text(low_side_base_csv, encoding="utf-8")
            lscp.write_text(low_side_cand_csv, encoding="utf-8")

            b_ds = parse_profiling_csv(bp, drop_first=0)
            f_ds = parse_profiling_csv(fp, drop_first=0)
            bn_ds = parse_profiling_csv(bnp, drop_first=0)
            c_ds = parse_profiling_csv(cp, drop_first=0)

            d_fake = diagnose_post_verify_mismatch("LoadBalance:2", b_ds, f_ds)
            self.assertEqual(d_fake.parallel_status, "FAKE_PARALLEL")
            self.assertIn(
                "FAKE_PARALLEL_EARLY_SYNC", {r.code for r in d_fake.root_causes}
            )

            d_benign = diagnose_post_verify_mismatch("LoadBalance:2", b_ds, bn_ds)
            self.assertEqual(d_benign.parallel_status, "TRUE_PARALLEL")
            self.assertIn(
                "BENIGN_CORE_SHARING_INFLATION",
                {r.code for r in d_benign.root_causes},
            )

            d_cont = diagnose_post_verify_mismatch("LoadBalance:2", b_ds, c_ds)
            self.assertEqual(d_cont.parallel_status, "TRUE_PARALLEL")
            self.assertGreaterEqual(d_cont.op_duration_inflation_ratio, 2.0)
            self.assertIn(
                "HARDWARE_CONTENTION_INFLATION", {r.code for r in d_cont.root_causes}
            )
            self.assertIn("触发了真并发（重叠", d_cont.summary)
            self.assertIn("并发争抢让单算子整体变慢", d_cont.summary)
            self.assertIn("L2 Cache 驱逐 / 访存争抢或核排队", d_cont.summary)
            self.assertIn("最终端到端", d_cont.summary)

            d_ls = diagnose_post_verify_mismatch(
                "MainStream:2",
                parse_profiling_csv(lsbp, drop_first=0),
                parse_profiling_csv(lscp, drop_first=0),
                actual_speedup_override=1.01,
            )
            self.assertIn(
                "LOW_SIDE_STREAM_COVERAGE", {r.code for r in d_ls.root_causes}
            )

    def test_dependency_choke_point_and_core_pinning_advice(self):
        soc_9362 = SocSpec("Ascend910_9362", 20, 40, "test")
        nodes = [
            GeNode("in0", "Data"),
            GeNode("slow_idx", "Index", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("fast_mm", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("cat_bar", "ConcatV2D", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("tail_a", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("tail_b", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
        ]
        edges = [
            GeEdge("in0", 0, "slow_idx", 0),
            GeEdge("in0", 0, "fast_mm", 0),
            GeEdge("slow_idx", 0, "cat_bar", 0),
            GeEdge("fast_mm", 0, "cat_bar", 1),
            GeEdge("cat_bar", 0, "tail_a", 0),
            GeEdge("cat_bar", 0, "tail_b", 0),
        ]
        g = GeGraph(
            name="ChokeAndPinGraph", nodes=nodes, edges=edges, stage_name="Build"
        )
        bundle = DiscoveredGraphBundle(
            graph_name="ChokeAndPinGraph", is_dynamic=False, primary_graph=g
        )
        # Low MTE2 -> both DEPENDENCY_CHOKE_POINT and CORE_PINNING_OPPORTUNITY should fire
        low_bw_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num,aic_mac_ratio,aic_mte2_ratio,aiv_mte2_ratio\n"
            "1,0,slow_idx,Index,AI_VECTOR_CORE,100,120.0,32,0,,,0.25\n"
            "1,0,fast_mm,MatMul,AI_CORE,220,30.0,16,0,0.4,0.25,\n"
            "1,0,cat_bar,ConcatV2D,AI_VECTOR_CORE,250,10.0,16,0,,,0.25\n"
            "1,0,tail_a,MatMul,AI_CORE,260,80.0,18,0,0.45,0.25,\n"
            "1,0,tail_b,MatMul,AI_CORE,340,80.0,18,0,0.45,0.25,\n"
        )
        # High MTE2 -> HBM bandwidth-walled, so CORE_PINNING_OPPORTUNITY must NOT fire!
        high_bw_csv = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num,aic_mac_ratio,aic_mte2_ratio,aiv_mte2_ratio\n"
            "1,0,slow_idx,Index,AI_VECTOR_CORE,100,120.0,32,0,,,0.80\n"
            "1,0,fast_mm,MatMul,AI_CORE,220,30.0,16,0,0.4,0.80,\n"
            "1,0,cat_bar,ConcatV2D,AI_VECTOR_CORE,250,10.0,16,0,,,0.80\n"
            "1,0,tail_a,MatMul,AI_CORE,260,80.0,18,0,0.45,0.80,\n"
            "1,0,tail_b,MatMul,AI_CORE,340,80.0,18,0,0.45,0.80,\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            lp = Path(tmp) / "low_bw.csv"
            hp = Path(tmp) / "high_bw.csv"
            lp.write_text(low_bw_csv, encoding="utf-8")
            hp.write_text(high_bw_csv, encoding="utf-8")

            ds_low = parse_profiling_csv(lp, drop_first=0)
            m_low = compute_dag_metrics(g, ds_low, soc_9362)
            cats_low = {
                f.category
                for f in diagnose_graph_bottlenecks(bundle, m_low, ds_low, soc_9362)
            }
            self.assertIn("DEPENDENCY_CHOKE_POINT", cats_low)
            self.assertIn("CORE_PINNING_OPPORTUNITY", cats_low)

            ds_hi = parse_profiling_csv(hp, drop_first=0)
            m_hi = compute_dag_metrics(g, ds_hi, soc_9362)
            cats_hi = {
                f.category
                for f in diagnose_graph_bottlenecks(bundle, m_hi, ds_hi, soc_9362)
            }
            self.assertNotIn("CORE_PINNING_OPPORTUNITY", cats_hi)

    def test_movement_breakdown_and_md_evidence_rendering(self):
        soc = SocSpec("Ascend910_9382", 24, 48, "test")
        nodes = [
            GeNode("in0", "Data"),
            GeNode(
                "block0/MatMul_a",
                "BatchMatMulV2",
                attrs={"_cube_vector_core_type": "AIC"},
            ),
            GeNode(
                "block0/Transpose_0",
                "Transpose",
                attrs={"_cube_vector_core_type": "AIV"},
            ),
            GeNode(
                "trans_TransData_0",
                "TransData",
                attrs={"_cube_vector_core_type": "AIV"},
            ),
            GeNode(
                "block0/MatMul_b",
                "BatchMatMulV2",
                attrs={"_cube_vector_core_type": "AIC"},
            ),
            GeNode(
                "trans_TransData_1",
                "TransData",
                attrs={"_cube_vector_core_type": "AIV"},
            ),
            GeNode(
                "block0/Softmax",
                "SoftmaxV2",
                attrs={"_cube_vector_core_type": "AIV"},
            ),
            GeNode(
                "block0/dense/MatMul",
                "BatchMatMulV2",
                attrs={"_cube_vector_core_type": "AIC"},
            ),
        ]
        edges = [
            GeEdge("in0", 0, "block0/MatMul_a", 0),
            GeEdge("block0/MatMul_a", 0, "block0/Transpose_0", 0),
            GeEdge("block0/Transpose_0", 0, "trans_TransData_0", 0),
            GeEdge("trans_TransData_0", 0, "block0/MatMul_b", 0),
            GeEdge("block0/MatMul_b", 0, "trans_TransData_1", 0),
            GeEdge("trans_TransData_1", 0, "block0/Softmax", 0),
            GeEdge("block0/Softmax", 0, "block0/dense/MatMul", 0),
        ]
        g = GeGraph(
            name="MoveEvidenceGraph", nodes=nodes, edges=edges, stage_name="Build"
        )
        bundle = DiscoveredGraphBundle(
            graph_name="MoveEvidenceGraph", is_dynamic=False, primary_graph=g
        )
        csv_text = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num,aic_mte2_ratio,aiv_mte2_ratio\n"
            "1,0,block0/MatMul_a,BatchMatMulV2,AI_CORE,100,40.0,20,0,0.85,\n"
            "1,0,block0/Transpose_0,Transpose,AI_VECTOR_CORE,140,25.0,32,0,,0.75\n"
            "1,0,trans_TransData_0,TransData,AI_VECTOR_CORE,165,25.0,32,0,,0.75\n"
            "1,0,block0/MatMul_b,BatchMatMulV2,AI_CORE,190,45.0,20,0,0.82,\n"
            "1,0,trans_TransData_1,TransData,AI_VECTOR_CORE,235,30.0,32,0,,0.80\n"
            "1,0,block0/Softmax,SoftmaxV2,AI_VECTOR_CORE,265,20.0,24,0,,0.65\n"
            "1,0,block0/dense/MatMul,BatchMatMulV2,AI_CORE,285,80.0,24,0,0.95,\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "op_summary.csv"
            p.write_text(csv_text, encoding="utf-8")
            ds = parse_profiling_csv(p, drop_first=0)
            metrics = compute_dag_metrics(g, ds, soc)
            findings = diagnose_graph_bottlenecks(bundle, metrics, ds, soc)
            by_cat = {f.category: f for f in findings}
            self.assertIn("REDUNDANT_DATA_MOVEMENT", by_cat)
            move_f = by_cat["REDUNDANT_DATA_MOVEMENT"]
            self.assertIn("TransData", move_f.evidence.get("by_op_type_us", {}))
            self.assertTrue(
                any("TransData" in r for r in move_f.ge_remediations),
                move_f.ge_remediations,
            )
            self.assertTrue(
                any("Transpose" in r for r in move_f.model_or_op_remediations),
                move_f.model_or_op_remediations,
            )
            self.assertIn("CORE_OR_BANDWIDTH_CONTENTION", by_cat)
            res_f = by_cat["CORE_OR_BANDWIDTH_CONTENTION"]
            self.assertTrue(res_f.evidence.get("top_mte2_ops"))

            md = render_markdown_report(
                {
                    "env_meta": {
                        "soc": {
                            "soc_name": "Ascend910_9382",
                            "ai_core_cnt": 24,
                            "vector_core_cnt": 48,
                            "source": "test",
                        },
                        "profiling_source": str(p),
                    },
                    "global_recommendation": {
                        "recommended_label": "default",
                        "ge_mode": "default",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.0,
                        "confidence": "high",
                        "rationale": [],
                    },
                    "graphs": [
                        {
                            "graph_name": "MoveEvidenceGraph",
                            "is_dynamic": False,
                            "metrics": {
                                "active_compute_nodes": 7,
                                "profile_match_ratio": 1.0,
                                "serial_duration_us": 265.0,
                                "critical_path_us": 265.0,
                                "theoretical_speedup": 1.0,
                                "min_path_cover_width": 1,
                            },
                            "recommendation": {
                                "recommended_config": "default",
                                "predicted_speedup": 1.0,
                                "confidence": "high",
                                "rationale": [],
                                "all_simulations": [],
                            },
                            "bottlenecks": [f.to_dict() for f in findings],
                        }
                    ],
                }
            )
            self.assertIn("按算子类型耗时拆解", md)
            self.assertIn("Top 热点算子定位", md)
            self.assertIn("trans_TransData_1", md)
            self.assertIn("Top 高 MTE2 算子（MTE2>=0.5，含计算流水对照）", md)
            self.assertNotIn("HBM", md)

    def test_high_mte2_distinguishes_memory_bound_and_dual_saturated(self):
        soc = SocSpec("Ascend910_9382", 24, 48, "test")
        nodes = [
            GeNode("in0", "Data"),
            GeNode(
                "moe/GroupedMatmul_0",
                "GroupedMatmul",
                attrs={"_cube_vector_core_type": "AIC"},
            ),
            GeNode(
                "attn/BatchMatMul_0",
                "BatchMatMulV2",
                attrs={"_cube_vector_core_type": "AIC"},
            ),
            GeNode(
                "elem/Fusion_0",
                "AutomaticBufferFusionOp",
                attrs={"_cube_vector_core_type": "AIV"},
            ),
            GeNode("out0", "NetOutput"),
        ]
        edges = [
            GeEdge("in0", 0, "moe/GroupedMatmul_0", 0),
            GeEdge("moe/GroupedMatmul_0", 0, "attn/BatchMatMul_0", 0),
            GeEdge("attn/BatchMatMul_0", 0, "elem/Fusion_0", 0),
            GeEdge("elem/Fusion_0", 0, "out0", 0),
        ]
        g = GeGraph(name="PipeSplitGraph", nodes=nodes, edges=edges, stage_name="Build")
        bundle = DiscoveredGraphBundle(
            graph_name="PipeSplitGraph", is_dynamic=False, primary_graph=g
        )
        csv_text = (
            "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Block Num,Mix Block Num,"
            "aic_mac_ratio,aic_mte2_ratio,aiv_vec_ratio,aiv_mte2_ratio\n"
            "1,0,moe/GroupedMatmul_0,GroupedMatmul,AI_CORE,0,200.0,20,0,0.90,0.91,,\n"
            "1,0,attn/BatchMatMul_0,BatchMatMulV2,AI_CORE,200,100.0,20,0,0.64,0.97,,\n"
            "1,0,elem/Fusion_0,AutomaticBufferFusionOp,AI_VECTOR_CORE,300,100.0,40,0,,,0.09,0.95\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = Path(tmp) / "op_summary.csv"
            p.write_text(csv_text, encoding="utf-8")
            ds = parse_profiling_csv(p, drop_first=0)
            metrics = compute_dag_metrics(g, ds, soc)
            self.assertAlmostEqual(metrics.high_mte2_duration_ratio, 1.0, places=3)
            self.assertAlmostEqual(metrics.dual_saturated_duration_ratio, 0.5, places=3)
            self.assertAlmostEqual(
                metrics.pure_memory_bound_duration_ratio, 0.5, places=3
            )

            findings = diagnose_graph_bottlenecks(bundle, metrics, ds, soc)
            target_cat = "CORE_OR_BANDWIDTH_CONTENTION"
            res_f = next(f for f in findings if f.category == target_cat)
            top_ops = res_f.evidence.get("top_mte2_ops", [])
            by_name = {item["op_name"]: item for item in top_ops}
            self.assertEqual(
                by_name["moe/GroupedMatmul_0"]["pipe_profile"], "dual_saturated"
            )
            self.assertEqual(
                by_name["attn/BatchMatMul_0"]["pipe_profile"], "memory_bound"
            )
            self.assertEqual(by_name["elem/Fusion_0"]["pipe_profile"], "memory_bound")

            md = render_markdown_report(
                {
                    "env_meta": {
                        "soc": {
                            "soc_name": "Ascend910_9382",
                            "ai_core_cnt": 24,
                            "vector_core_cnt": 48,
                            "source": "test",
                        },
                        "profiling_source": str(p),
                    },
                    "global_recommendation": {
                        "recommended_label": "default",
                        "ge_mode": "default",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.0,
                        "confidence": "high",
                        "rationale": [],
                    },
                    "graphs": [
                        {
                            "graph_name": "PipeSplitGraph",
                            "is_dynamic": False,
                            "metrics": metrics.to_summary_dict(),
                            "recommendation": {
                                "recommended_config": "default",
                                "predicted_speedup": 1.0,
                                "confidence": "high",
                                "rationale": [],
                                "all_simulations": [],
                            },
                            "bottlenecks": [f.to_dict() for f in findings],
                        }
                    ],
                }
            )
            self.assertIn("计算访存双满载", md)
            self.assertIn("访存受限", md)
            self.assertIn("MAC=`0.90`", md)
            self.assertNotIn("HBM", md)


if __name__ == "__main__":
    unittest.main()
