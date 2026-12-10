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

"""Tests for DAG metrics, multistream simulator, recommender, and pre-run no-benefit reasons."""

import tempfile
import unittest
from pathlib import Path

from ge_ms_advisor.analysis import (
    analyze_pre_run_no_benefit,
    compute_dag_metrics,
    parse_candidate_config,
    recommend_for_static_graph,
    recommend_global_config,
)
from ge_ms_advisor.parsers import (
    GeEdge,
    GeGraph,
    GeNode,
    SocSpec,
    export_minidag_profiling_csv,
    parse_profiling_csv,
)
from ge_ms_advisor.parsers.ge_proto_parser import GeTensorDesc


def _make_graph(name: str, nodes: list, edges: list) -> GeGraph:
    g = GeGraph(name=name, stage_name="Build")
    for idx, n in enumerate(nodes):
        n.topo_index = idx
    g.nodes = nodes
    g.edges = edges
    return g


def _write_prof(tmp: str, rows: list) -> Path:
    path = Path(tmp) / "op_summary.csv"
    header = (
        "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
        "Task Duration(us),Block Num,Mix Block Num,aic_mte2_ratio,aiv_mte2_ratio\n"
    )
    body = "".join(f"{r}\n" for r in rows)
    path.write_text(header + body, encoding="utf-8")
    return path


class TestSimulatorAndRecommender(unittest.TestCase):
    def setUp(self):
        self.soc = SocSpec("Ascend910B2", 24, 48, "test")

    def test_serial_chain_pruned_to_default_with_reason(self):
        nodes = [
            GeNode("src", "Data"),
            GeNode("op1", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("op2", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("op3", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
        ]
        edges = [
            GeEdge("src", 0, "op1", 0),
            GeEdge("op1", 0, "op2", 0),
            GeEdge("op2", 0, "op3", 0),
        ]
        g = _make_graph("SerialGraph", nodes, edges)
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_prof(
                tmp,
                [
                    "1,0,op1,MatMul,AI_CORE,100,100.0,12,0,0.2,",
                    "1,0,op2,Add,AI_VECTOR_CORE,200,50.0,12,0,,0.2",
                    "1,0,op3,MatMul,AI_CORE,250,100.0,12,0,0.2,",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            metrics = compute_dag_metrics(g, ds, self.soc)
            rec = recommend_for_static_graph(
                g,
                metrics,
                self.soc,
                extra_configs=[parse_candidate_config("LoadBalance:2")],
            )
            self.assertEqual(rec.recommended_config, "default")
            # Even when pruned, user extra config is still simulated in all_simulations
            sim_labels = {s.config.label for s in rec.all_simulations}
            self.assertIn("LoadBalance:2", sim_labels)

            reasons = analyze_pre_run_no_benefit(metrics, rec, ds, self.soc)
            codes = {r.code for r in reasons}
            self.assertIn("SERIAL_BOUND", codes)

    def test_four_branch_parallel_graph_recommends_multistream(self):
        nodes = [GeNode("in0", "Data")]
        edges = []
        prof_rows = []
        t = 100.0
        for b in range(4):
            a = f"b{b}_op1"
            c = f"b{b}_op2"
            nodes.append(GeNode(a, "Add", attrs={"_cube_vector_core_type": "AIV"}))
            nodes.append(GeNode(c, "Mul", attrs={"_cube_vector_core_type": "AIV"}))
            edges.append(GeEdge("in0", 0, a, 0))
            edges.append(GeEdge(a, 0, c, 0))
            prof_rows.append(f"1,0,{a},Add,AI_VECTOR_CORE,{t},80.0,8,0,,0.2")
            t += 80.0
            prof_rows.append(f"1,0,{c},Mul,AI_VECTOR_CORE,{t},80.0,8,0,,0.2")
            t += 80.0
        nodes.append(GeNode("join", "AddN", attrs={"_cube_vector_core_type": "AIV"}))
        for b in range(4):
            edges.append(GeEdge(f"b{b}_op2", 0, "join", b))
        prof_rows.append(f"1,0,join,AddN,AI_VECTOR_CORE,{t},20.0,8,0,,0.2")

        g = _make_graph("FourBranch", nodes, edges)
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_prof(tmp, prof_rows)
            ds = parse_profiling_csv(p, drop_first=0)
            clean_p = export_minidag_profiling_csv(ds, Path(tmp) / "clean.csv")
            metrics = compute_dag_metrics(g, ds, self.soc)
            self.assertEqual(metrics.min_path_cover_width, 4)
            self.assertGreater(metrics.theoretical_speedup, 3.0)

            rec = recommend_for_static_graph(
                g, metrics, self.soc, profiling_csv_path=clean_p
            )
            self.assertNotEqual(rec.recommended_config, "default")
            self.assertGreater(rec.predicted_speedup, 2.5)

    def test_cv_heterogeneous_complementary_graph(self):
        nodes = [
            GeNode("in0", "Data"),
            GeNode("aic_1", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("aiv_1", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("aic_2", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("aiv_2", "Mul", attrs={"_cube_vector_core_type": "AIV"}),
            GeNode("join", "Add", attrs={"_cube_vector_core_type": "AIV"}),
        ]
        edges = [
            GeEdge("in0", 0, "aic_1", 0),
            GeEdge("aic_1", 0, "aic_2", 0),
            GeEdge("in0", 0, "aiv_1", 0),
            GeEdge("aiv_1", 0, "aiv_2", 0),
            GeEdge("aic_2", 0, "join", 0),
            GeEdge("aiv_2", 0, "join", 1),
        ]
        g = _make_graph("CvGraph", nodes, edges)
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_prof(
                tmp,
                [
                    "1,0,aic_1,MatMul,AI_CORE,100,120.0,24,0,0.2,",
                    "1,0,aic_2,MatMul,AI_CORE,220,120.0,24,0,0.2,",
                    "1,0,aiv_1,Add,AI_VECTOR_CORE,340,120.0,48,0,,0.2",
                    "1,0,aiv_2,Mul,AI_VECTOR_CORE,460,120.0,48,0,,0.2",
                    "1,0,join,Add,AI_VECTOR_CORE,580,20.0,16,0,,0.2",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            metrics = compute_dag_metrics(g, ds, self.soc)
            rec = recommend_for_static_graph(g, metrics, self.soc)
            cv_sim = next(s for s in rec.all_simulations if s.config.label == "cv")
            self.assertEqual(cv_sim.required_streams, 2)
            self.assertGreater(cv_sim.predicted_speedup, 1.7)

    def test_core_saturated_same_engine_graph_kept_default(self):
        # Two independent heavy MatMul branches, each saturating all 24 AIC cores!
        nodes = [
            GeNode("in0", "Data"),
            GeNode("mm1", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("mm2", "MatMul", attrs={"_cube_vector_core_type": "AIC"}),
            GeNode("join", "Add", attrs={"_cube_vector_core_type": "AIV"}),
        ]
        edges = [
            GeEdge("in0", 0, "mm1", 0),
            GeEdge("in0", 0, "mm2", 0),
            GeEdge("mm1", 0, "join", 0),
            GeEdge("mm2", 0, "join", 1),
        ]
        g = _make_graph("CoreSatGraph", nodes, edges)
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_prof(
                tmp,
                [
                    "1,0,mm1,MatMul,AI_CORE,100,200.0,24,0,0.85,",
                    "1,0,mm2,MatMul,AI_CORE,300,200.0,24,0,0.85,",
                    "1,0,join,Add,AI_VECTOR_CORE,500,10.0,8,0,,0.2",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            metrics = compute_dag_metrics(g, ds, self.soc)
            rec = recommend_for_static_graph(g, metrics, self.soc)
            # Hardware core cap prevents mm1 and mm2 from overlapping on 24 AIC cores
            self.assertEqual(rec.recommended_config, "default")
            reasons = analyze_pre_run_no_benefit(metrics, rec, ds, self.soc)
            codes = {r.code for r in reasons}
            self.assertIn("CORE_SATURATED", codes)
            self.assertIn("BANDWIDTH_BOUND", codes)

    def test_global_recommendation_across_multiple_graphs(self):
        # Graph A: serial 100us; Graph B: 2-branch parallel 400us -> global should favor multi-stream
        g_a = _make_graph(
            "GraphA",
            [
                GeNode("a1", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("a2", "Mul", attrs={"_cube_vector_core_type": "AIV"}),
            ],
            [GeEdge("a1", 0, "a2", 0)],
        )
        g_b = _make_graph(
            "GraphB",
            [
                GeNode("bi", "Data"),
                GeNode("b1a", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("b1b", "Mul", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("b2a", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("b2b", "Mul", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("bj", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            ],
            [
                GeEdge("bi", 0, "b1a", 0),
                GeEdge("b1a", 0, "b1b", 0),
                GeEdge("bi", 0, "b2a", 0),
                GeEdge("b2a", 0, "b2b", 0),
                GeEdge("b1b", 0, "bj", 0),
                GeEdge("b2b", 0, "bj", 1),
            ],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_prof(
                tmp,
                [
                    "1,0,a1,Add,AI_VECTOR_CORE,100,50.0,8,0,,0.2",
                    "1,0,a2,Mul,AI_VECTOR_CORE,150,50.0,8,0,,0.2",
                    "2,0,b1a,Add,AI_VECTOR_CORE,200,100.0,8,0,,0.2",
                    "2,0,b1b,Mul,AI_VECTOR_CORE,300,100.0,8,0,,0.2",
                    "2,0,b2a,Add,AI_VECTOR_CORE,400,100.0,8,0,,0.2",
                    "2,0,b2b,Mul,AI_VECTOR_CORE,500,100.0,8,0,,0.2",
                    "2,0,bj,Add,AI_VECTOR_CORE,600,20.0,8,0,,0.2",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            clean_p = export_minidag_profiling_csv(ds, Path(tmp) / "clean.csv")
            m_a = compute_dag_metrics(g_a, ds, self.soc)
            m_b = compute_dag_metrics(g_b, ds, self.soc)
            rec_a = recommend_for_static_graph(
                g_a, m_a, self.soc, profiling_csv_path=clean_p
            )
            rec_b = recommend_for_static_graph(
                g_b, m_b, self.soc, profiling_csv_path=clean_p
            )
            self.assertEqual(rec_a.recommended_config, "default")
            self.assertNotEqual(rec_b.recommended_config, "default")

            g_rec = recommend_global_config(
                [rec_a, rec_b], {"GraphA": m_a, "GraphB": m_b}
            )
            self.assertNotEqual(g_rec.recommended_config, "default")
            self.assertGreater(g_rec.weighted_predicted_speedup, 1.3)

    def test_tie_breaker_prefers_smaller_integer_stream_count(self):
        from ge_ms_advisor.analysis.recommender import _config_tie_key

        c2 = parse_candidate_config("LoadBalance:2")
        c12 = parse_candidate_config("LoadBalance:12")
        c2p = parse_candidate_config("LoadBalance:2+prof")
        self.assertLess(_config_tie_key(c2), _config_tie_key(c12))
        self.assertLess(_config_tie_key(c2), _config_tie_key(c2p))

    def test_diverse_top_k_covers_multiple_stream_tiers(self):
        from ge_ms_advisor.analysis.recommender import select_diverse_top_k

        ordered = [
            parse_candidate_config("LoadBalance:6"),
            parse_candidate_config("MainStream:6"),
            parse_candidate_config("LoadBalance:6+prof"),
            parse_candidate_config("LoadBalance:12"),
            parse_candidate_config("LoadBalance:2"),
            parse_candidate_config("cv"),
        ]
        picked = select_diverse_top_k(
            ordered,
            k=3,
            get_strategy_and_streams=lambda c: (c.strategy, c.max_streams),
        )
        labels = [c.label for c in picked]
        # Must keep #1 (LoadBalance:6) and diversify across high (12) and low (2) tiers
        self.assertEqual(labels, ["LoadBalance:6", "LoadBalance:12", "LoadBalance:2"])

    def test_block_sharing_overlap_and_tiny_graph_fixed_overhead(self):
        # 1) 4-branch AIV graph with 30/40 blocks each (30+30 > 40): Ascend shares blocks
        soc_9362 = SocSpec("Ascend910_9362", 20, 40, "test")
        nodes = [GeNode("in0", "Data")]
        edges = []
        prof_rows = []
        t = 100.0
        for b in range(4):
            op = f"br_{b}"
            nodes.append(GeNode(op, "Add", attrs={"_cube_vector_core_type": "AIV"}))
            edges.append(GeEdge("in0", 0, op, 0))
            prof_rows.append(f"1,0,{op},Add,AI_VECTOR_CORE,{t},40.0,30,0,,0.25")
            t += 40.0
        g_big = _make_graph("BlockShare4Branch", nodes, edges)

        # 2) Tiny 2-branch graph (~12us serial): fixed step + stream launch overhead suppresses gain
        g_tiny = _make_graph(
            "TinyDualBranch",
            [
                GeNode("in0", "Data"),
                GeNode("t0", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("t1", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("tj", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            ],
            [
                GeEdge("in0", 0, "t0", 0),
                GeEdge("in0", 0, "t1", 0),
                GeEdge("t0", 0, "tj", 0),
                GeEdge("t1", 0, "tj", 1),
            ],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p_big = _write_prof(tmp, prof_rows)
            ds_big = parse_profiling_csv(p_big, drop_first=0)
            m_big = compute_dag_metrics(g_big, ds_big, soc_9362)
            rec_big = recommend_for_static_graph(g_big, m_big, soc_9362)
            self.assertNotEqual(rec_big.recommended_config, "default")
            self.assertGreater(rec_big.predicted_speedup, 1.05)

            p_tiny = _write_prof(
                tmp,
                [
                    "1,0,t0,Add,AI_VECTOR_CORE,100,4.0,16,0,,0.3",
                    "1,0,t1,Add,AI_VECTOR_CORE,104,4.0,16,0,,0.3",
                    "1,0,tj,Add,AI_VECTOR_CORE,108,4.0,16,0,,0.3",
                ],
            )
            ds_tiny = parse_profiling_csv(p_tiny, drop_first=0)
            m_tiny = compute_dag_metrics(g_tiny, ds_tiny, soc_9362)
            rec_tiny = recommend_for_static_graph(g_tiny, m_tiny, soc_9362)
            self.assertEqual(rec_tiny.recommended_config, "default")

    def test_l2_cache_thrashing_risk_on_high_mte2_working_set(self):
        soc = SocSpec("Ascend910_9382", 24, 48, "test", l2_cache_mb=64.0)
        nodes = [GeNode("in0", "Data")]
        edges = []
        prof_rows = []
        t = 100.0
        for b in range(4):
            op = f"mm_{b}"
            # ~16 MB working set per branch -> 4 concurrent branches ~ 64 MB == L2
            descs = [GeTensorDesc(dtype="DT_FLOAT16", shape=[2048, 2048])]
            nodes.append(
                GeNode(
                    op,
                    "BatchMatMulV2",
                    input_descs=descs,
                    output_descs=descs,
                    attrs={"_cube_vector_core_type": "AIC"},
                )
            )
            edges.append(GeEdge("in0", 0, op, 0))
            prof_rows.append(f"1,0,{op},BatchMatMulV2,AI_CORE,{t},80.0,12,0,0.90,")
            t += 80.0
        g = _make_graph("HighMte2L2Thrash", nodes, edges)
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_prof(tmp, prof_rows)
            ds = parse_profiling_csv(p, drop_first=0)
            m = compute_dag_metrics(g, ds, soc)
            rec = recommend_for_static_graph(g, m, soc)
            non_def = [s for s in rec.all_simulations if s.config.label != "default"]
            self.assertTrue(non_def)
            self.assertTrue(
                any(s.l2_thrashing_risk == "high" for s in non_def),
                f"Expected high L2 thrashing risk, got {[s.l2_thrashing_risk for s in non_def]}",
            )
            self.assertGreater(max(s.peak_concurrent_ws_mb for s in non_def), 30.0)


if __name__ == "__main__":
    unittest.main()
