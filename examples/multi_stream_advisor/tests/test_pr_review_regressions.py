#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ----------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------

"""Regression tests covering all PR 6473 code-review findings (P1.1-P1.10, P2.11-P2.23)."""

from __future__ import annotations

import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

from ge_ms_advisor.analysis.dag_metrics import compute_dag_metrics
from ge_ms_advisor.analysis.graph_classifier import discover_graphs_from_dir
from ge_ms_advisor.analysis.no_benefit_analyzer import diagnose_post_verify_mismatch
from ge_ms_advisor.analysis.recommender import (
    CandidateConfig,
    GlobalRecommendation,
    recommend_for_static_graph,
    recommend_global_config,
)
from ge_ms_advisor.analysis.simulator import (
    _import_multistream,
    _plan_multistream_dag,
    _simulate_schedule,
    _with_soc_runtime_stub,
    simulate_candidate,
)
from ge_ms_advisor.cli import main as cli_main
from ge_ms_advisor.collectors.local_collector import LocalCollector
from ge_ms_advisor.parsers import soc_detector
from ge_ms_advisor.parsers.ge_proto_parser import (
    GeEdge,
    GeGraph,
    GeNode,
    GeTensorDesc,
    extract_filename_metadata,
)
from ge_ms_advisor.parsers.profiling_parser import (
    parse_profiling_csv,
    select_steady_step_records,
)
from ge_ms_advisor.parsers.soc_detector import SocSpec, detect_soc_spec
from ge_ms_advisor.reporting.md_reporter import render_markdown_report
from ge_ms_advisor.verification.board_verifier import (
    _aggregate_multigraph_steps,
    _compute_realized_gain_ratio,
    build_verification_candidates,
    run_board_verification,
)

_OP_SUM_HDR = (
    "Model ID,Stream ID,Op Name,OP Type,Task Type,"
    "Task Start Time(us),Task Duration(us),Block Num,Mix Block Num"
)
_OP_SUM_AIV_HDR = _OP_SUM_HDR + ",aiv_vec_ratio,aiv_mte2_ratio"
_OP_SUM_STEP_HDR = (
    "Model ID,Step ID,Stream ID,Op Name,OP Type,Task Type,"
    "Task Start Time(us),Task Duration(us),Block Num,Mix Block Num"
)


def _make_graph(name, nodes, edges, attrs=None, stage_name="Build"):
    return GeGraph(
        name=name,
        nodes=list(nodes),
        edges=list(edges),
        attrs=dict(attrs or {}),
        stage_name=stage_name,
    )


def _write_csv(directory, filename, header, rows):
    path = Path(directory) / filename
    path.write_text("\n".join([header] + list(rows)) + "\n", encoding="utf-8")
    return path


def _write_proto_text(path, graph_name, extra_nodes="", graph_attrs=""):
    text = f"""graph {{
  name: "{graph_name}"
  op {{
    name: "in0"
    type: "Data"
    stream_id: -1
    output_desc {{
      dtype: DT_FLOAT16
      shape {{ dim: 1 dim: 64 }}
    }}
  }}
{extra_nodes}
  op {{
    name: "out0"
    type: "NetOutput"
    input: "in0:0"
    stream_id: 0
  }}
{graph_attrs}
}}
"""
    Path(path).write_text(text, encoding="utf-8")


class TestPrReviewRegressions(unittest.TestCase):
    def test_p1_01_multigraph_e2e_rejects_regression(self):
        rep = self._verify_multigraph(second_steps=6)
        self.assertTrue(rep.verified)
        self.assertEqual(rep.measurement_scope, "multi_graph_e2e")
        self.assertEqual(len(rep.measured_objects), 2)
        self.assertEqual(rep.winner_label, "default")
        self.assertTrue(rep.rolled_back_to_default)
        lb_entry = next(e for e in rep.entries if e.label == "LoadBalance:2")
        self.assertAlmostEqual(lb_entry.median_us, 400.0, places=2)
        self.assertAlmostEqual(lb_entry.actual_speedup, 0.5, places=2)

    def test_incomplete_multigraph_candidate_cannot_trigger_early_stop(self):
        rep = self._verify_multigraph(second_steps=3)
        self.assertFalse(rep.early_stopped)
        self.assertEqual(rep.winner_label, "default")
        entries = {e.label: e for e in rep.entries}
        self.assertEqual(entries["default"].median_us, 200.0)
        self.assertEqual(entries["MainStream:2"].median_us, 400.0)
        incomplete = entries["LoadBalance:2"]
        self.assertEqual((incomplete.valid_runs, incomplete.steps), (0, 0))
        self.assertIsNone(incomplete.median_us)
        self.assertIsNone(incomplete.actual_speedup)
        self.assertIn("multi-graph", incomplete.reasons)

    def test_missing_second_graph_does_not_reduce_batch_to_single_graph(self):
        rep = self._verify_multigraph(second_steps=0)
        self.assertEqual(rep.measurement_scope, "multi_graph_e2e")
        self.assertFalse(rep.early_stopped)
        self.assertEqual(rep.winner_label, "default")
        self.assertIsNone(
            next(e for e in rep.entries if e.label == "LoadBalance:2").median_us
        )

    def test_multigraph_counts_only_matching_step_ids(self):
        with tempfile.TemporaryDirectory() as tmp:
            trial = Path(tmp) / "trial_000"
            trial.mkdir()
            rows = ["execution,mode,step,cost_us"]
            for model, steps in ((1, (1, 2, 4)), (2, (1, 3, 4))):
                rows.extend(
                    f"model:{model},default,{step},{step * 10}" for step in steps
                )
            (trial / "steps.csv").write_text("\n".join(rows), encoding="utf-8")

            def aggregate(min_steps):
                result, _, _ = _aggregate_multigraph_steps(
                    Path(tmp), {"default": {}}, drop_first=1, min_steps=min_steps
                )
                return result["default"]

            self.assertEqual(aggregate(3)["valid_trials"], 0)
            retained = aggregate(2)
            self.assertEqual(retained["steps"], 2)
            self.assertEqual(retained["mean_us"], 50.0)

    def _verify_multigraph(self, second_steps):
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / "fake_driver.py"
            driver.write_text(
                "\n".join(
                    [
                        "import json, sys",
                        "from pathlib import Path",
                        "args = sys.argv[1:]",
                        "out = Path(args[args.index('--output-dir') + 1])",
                        "cfgs = args[args.index('--configs') + 1].split(',')",
                        "if 'default' not in cfgs:",
                        "    cfgs = ['default'] + cfgs",
                        "run_dir = out / 'run_mock'",
                        "run_dir.mkdir(parents=True, exist_ok=True)",
                        "summaries = []",
                        "for idx, cfg in enumerate(cfgs):",
                        "    tdir = run_dir / f'trial_{idx:02d}'",
                        "    tdir.mkdir(parents=True, exist_ok=True)",
                        "    if cfg == 'default':",
                        "        g1, g2 = 100.0, 100.0",
                        "    else:",
                        "        g1, g2 = 50.0, 350.0",
                        "    rows = ['execution,api,mode,step,start_us,end_us,cost_us,sync_us,ret,sync_ret']",
                        "    for s in range(0, 6):",
                        "        rows.append(f'model:1,NnExecute,{cfg},{s},{s*1000},{s*1000+g1},{g1},0,0,0')",
                        f"        if cfg == 'LoadBalance:2' and s >= {second_steps}:",
                        "            continue",
                        "        rows.append(f'model:2,NnExecute,{cfg},{s},{s*1000+500},{s*1000+500+g2},{g2},0,0,0')",
                        "    (tdir / 'steps.csv').write_text('\\n'.join(rows) + '\\n')",
                        "    # Driver summary mistakenly reports only graph_1 (2.0x)",
                        "    summaries.append(",
                        "        {'config': cfg, 'valid_trials': 1, 'steps': 5,",
                        "         'median_us': g1, 'speedup': 100.0 / g1}",
                        "    )",
                        "trials = [{'config': cfg, 'exit_code': 0} for cfg in cfgs]",
                        "failed = run_dir / f'trial_{len(cfgs):03d}_default_r2'",
                        "failed.mkdir()",
                        "(failed / 'steps.csv').write_text('execution,mode,step,cost_us\\n' +",
                        "    ''.join(f'model:{k},default,{s},900\\n' for k in (1, 2) for s in range(6)))",
                        "trials.append({'valid': False, 'exit_code': 1})",
                        "payload = {'summaries': summaries, 'trials': trials}",
                        "(run_dir / 'summary.json').write_text(json.dumps(payload))",
                    ]
                ),
                encoding="utf-8",
            )
            g_rec = GlobalRecommendation(
                recommended_config="LoadBalance:2",
                recommended_ge_mode="LoadBalance:2",
                requires_profiling_env=False,
                weighted_predicted_speedup=1.50,
                confidence="high",
                ranked_configs=[
                    {
                        "config": "LoadBalance:2",
                        "ge_mode": "LoadBalance:2",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.50,
                    },
                    {
                        "config": "MainStream:2",
                        "ge_mode": "MainStream:2",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.25,
                    },
                ],
                top_candidates=["LoadBalance:2", "MainStream:2"],
            )
            return run_board_verification(
                "echo ok",
                g_rec,
                Path(tmp) / "verify",
                autotune_script=driver,
                repeat=1,
                drop_first=1,
                min_steps=5,
                early_stop=True,
                verify_top_k=2,
            )

    def test_p1_02_cross_batch_baseline_normalization_no_false_early_stop(self):
        with tempfile.TemporaryDirectory() as tmp:
            state_file = Path(tmp) / "batch_idx.txt"
            driver = Path(tmp) / "fake_driver.py"
            driver.write_text(
                "\n".join(
                    [
                        "import json, sys",
                        "from pathlib import Path",
                        "args = sys.argv[1:]",
                        "out = Path(args[args.index('--output-dir') + 1])",
                        "cfgs = args[args.index('--configs') + 1].split(',')",
                        "if 'default' not in cfgs:",
                        "    cfgs = ['default'] + cfgs",
                        f"sf = Path({str(state_file)!r})",
                        "bidx = int(sf.read_text()) if sf.exists() else 0",
                        "sf.write_text(str(bidx + 1))",
                        "base_us = 100.0 if bidx == 0 else 50.0",
                        "run_dir = out / 'run_mock'",
                        "run_dir.mkdir(parents=True, exist_ok=True)",
                        "summaries = []",
                        "for cfg in cfgs:",
                        "    summaries.append(",
                        "        {'config': cfg, 'valid_trials': 1, 'steps': 5,",
                        "         'median_us': base_us, 'speedup': 1.0}",
                        "    )",
                        "(run_dir / 'summary.json').write_text(json.dumps({'summaries': summaries}))",
                    ]
                ),
                encoding="utf-8",
            )
            g_rec = GlobalRecommendation(
                recommended_config="LoadBalance:2",
                recommended_ge_mode="LoadBalance:2",
                requires_profiling_env=False,
                weighted_predicted_speedup=1.30,
                confidence="high",
                ranked_configs=[
                    {
                        "config": "LoadBalance:2",
                        "ge_mode": "LoadBalance:2",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.30,
                    },
                    {
                        "config": "MainStream:2",
                        "ge_mode": "MainStream:2",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.25,
                    },
                    {
                        "config": "cv",
                        "ge_mode": "cv",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.20,
                    },
                ],
                top_candidates=["LoadBalance:2", "MainStream:2", "cv"],
            )
            rep = run_board_verification(
                "echo ok",
                g_rec,
                Path(tmp) / "verify",
                verify_top_k=3,
                autotune_script=driver,
                early_stop=True,
            )
            self.assertFalse(rep.early_stopped)
            self.assertEqual(rep.skipped_candidates, [])
            self.assertEqual(rep.winner_label, "default")
            for entry in rep.entries:
                if entry.label != "default":
                    self.assertAlmostEqual(entry.actual_speedup, 1.0, places=3)

    def test_p1_03_zero_valid_steps_marks_verification_failed_and_nonzero_cli(self):
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / "empty_driver.py"
            driver.write_text(
                "\n".join(
                    [
                        "import json, sys",
                        "from pathlib import Path",
                        "args = sys.argv[1:]",
                        "out = Path(args[args.index('--output-dir') + 1])",
                        "cfgs = args[args.index('--configs') + 1].split(',')",
                        "if 'default' not in cfgs:",
                        "    cfgs = ['default'] + cfgs",
                        "run_dir = out / 'run_mock'",
                        "run_dir.mkdir(parents=True, exist_ok=True)",
                        "summaries = [",
                        "    {'config': c, 'valid_trials': 0, 'steps': 0,",
                        "     'median_us': None, 'speedup': None}",
                        "    for c in cfgs",
                        "]",
                        "(run_dir / 'summary.json').write_text(json.dumps({'summaries': summaries}))",
                    ]
                ),
                encoding="utf-8",
            )
            report_json = Path(tmp) / "report.json"
            payload = {
                "schema_version": "ge_ms_advisor.report.v1",
                "run_dir": tmp,
                "env_meta": {"soc": {"soc_version": "TestSoC", "ai_core_cnt": 20}},
                "global_recommendation": {
                    "recommended_config": "LoadBalance:2",
                    "recommended_ge_mode": "LoadBalance:2",
                    "requires_profiling_env": False,
                    "weighted_predicted_speedup": 1.4,
                    "confidence": "high",
                    "min_speedup": 1.05,
                    "ranked_configs": [
                        {
                            "config": "LoadBalance:2",
                            "ge_mode": "LoadBalance:2",
                            "use_profiling": False,
                            "weighted_predicted_speedup": 1.4,
                        }
                    ],
                    "top_candidates": ["LoadBalance:2"],
                },
                "graphs": [],
                "verification": None,
            }
            import json

            report_json.write_text(json.dumps(payload), encoding="utf-8")
            rc = cli_main(
                [
                    "verify",
                    "--report-json",
                    str(report_json),
                    "--command",
                    "echo ok",
                    "--autotune-script",
                    str(driver),
                ]
            )
            self.assertNotEqual(rc, 0)
            updated = json.loads(report_json.read_text(encoding="utf-8"))
            self.assertFalse(updated["verification"]["verified"])
            self.assertTrue(updated["verification"]["failure_reason"])
            md = render_markdown_report(updated)
            self.assertNotIn("经上板实测验证", md)
            self.assertIn("验证失败", md)

            self.assertNotIn("实测胜出配置", md)

    def test_verify_without_driver_never_announces_a_winner(self):
        import io
        import json
        from contextlib import redirect_stdout

        with tempfile.TemporaryDirectory() as tmp:
            report = Path(tmp) / "report.json"
            rec = GlobalRecommendation("default", "default", False, 1.0, "high")
            report.write_text(
                json.dumps({"global_recommendation": rec.to_dict(), "graphs": []}),
                encoding="utf-8",
            )
            args = [
                "verify",
                "--report-json",
                str(report),
                "--command",
                "echo ok",
                "--autotune-script",
                str(Path(tmp) / "missing.py"),
            ]
            for extras, expected in (([], 0), (["--extra-configs", "MainStream:2"], 1)):
                with self.subTest(extras=extras), redirect_stdout(io.StringIO()) as out:
                    rc = cli_main(args + extras)
                    self.assertEqual(rc, expected)
                    self.assertNotIn("verification winner", out.getvalue())
                    result = json.loads(report.read_text(encoding="utf-8"))[
                        "verification"
                    ]
                    self.assertFalse(result["executed"])
                    self.assertFalse(result["verified"])
                    self.assertTrue(result["skipped_reason"])

    def test_p1_04_current_ge_filename_with_graph_id_and_aclop(self):
        seq1, gid1, st1 = extract_filename_metadata(
            "ge_proto_00010_graph_7_ComputeGraphBeforeLowering.txt"
        )
        self.assertEqual(seq1, 10)
        self.assertEqual(gid1, 7)
        self.assertEqual(st1, "ComputeGraphBeforeLowering")
        seq2, gid2, st2 = extract_filename_metadata(
            "ge_proto_00012_aclop_graph_9_Build.txt"
        )
        self.assertEqual(seq2, 12)
        self.assertEqual(gid2, 9)
        self.assertEqual(st2, "Build")

        with tempfile.TemporaryDirectory() as tmp:
            p1 = Path(tmp) / "ge_proto_00010_graph_7_ComputeGraphBeforeLowering.txt"
            p2 = Path(tmp) / "ge_proto_00011_graph_7_ExecuteGraphAfterSplit.txt"
            _write_proto_text(p1, "MyGraph")
            _write_proto_text(p2, "MyGraph")
            bundles = discover_graphs_from_dir(tmp)
            self.assertEqual(len(bundles), 1)
            self.assertEqual(
                bundles[0].primary_graph.stage_name, "ComputeGraphBeforeLowering"
            )
            self.assertIn("ExecuteGraphAfterSplit", bundles[0].stage_graphs)

    def test_p1_05_static_with_after_dsp_and_dynamic_build_with_root_flag(self):
        with tempfile.TemporaryDirectory() as tmp:
            # 1) Legacy static graph with AfterDynamicShapePartition must stay static
            dir_static = Path(tmp) / "static_case"
            dir_static.mkdir()
            _write_proto_text(
                dir_static / "ge_proto_00001_AfterDynamicShapePartition.txt",
                "StaticModel",
            )
            _write_proto_text(dir_static / "ge_proto_00002_Build.txt", "StaticModel")
            b_static = discover_graphs_from_dir(dir_static)
            self.assertEqual(len(b_static), 1)
            self.assertFalse(b_static[0].is_dynamic)

            # 2) Build-only graph with _graph_unknown_flag=true and -1 on Data/NetOutput -> dynamic
            dir_dyn = Path(tmp) / "dyn_case"
            dir_dyn.mkdir()
            dyn_text = """graph {
  name: "DynBuildModel"
  op {
    name: "in0"
    type: "Data"
    stream_id: -1
    output_desc {
      dtype: DT_FLOAT16
      shape { dim: -1 dim: 64 }
    }
  }
  op {
    name: "out0"
    type: "NetOutput"
    input: "in0:0"
    stream_id: 0
    input_desc {
      dtype: DT_FLOAT16
      shape { dim: -1 dim: 64 }
    }
  }
  attr {
    key: "_graph_unknown_flag"
    value { b: true }
  }
}
"""
            (dir_dyn / "ge_proto_00005_Build.txt").write_text(
                dyn_text, encoding="utf-8"
            )
            b_dyn = discover_graphs_from_dir(dir_dyn)
            self.assertEqual(len(b_dyn), 1)
            self.assertTrue(b_dyn[0].is_dynamic)
            joined = " ".join(b_dyn[0].dynamic_reasons)
            self.assertIn("_graph_unknown_flag", joined)
            self.assertIn("dynamic_tensor_dims:2_nodes", joined)

    def test_p1_06_baseline_env_isolation_and_existing_multistream_no_double_count(
        self,
    ):
        with mock.patch.dict(
            os.environ,
            {
                "GE_AUTO_MULTISTREAM_PARALLEL_MODE": "LoadBalance:4",
                "MINIDAG_PROFILING_PATH": "/stale/prof.csv",
            },
        ):
            collector = LocalCollector("echo ok", use_msprof=False)
            env = collector.build_env(Path("/tmp/dump_test"))
            self.assertNotIn("GE_AUTO_MULTISTREAM_PARALLEL_MODE", env)
            self.assertNotIn("MINIDAG_PROFILING_PATH", env)

        # Already-parallel 2-stream baseline (100us on stream 0 + 100us on stream 1)
        soc = SocSpec("TestSoC", 24, 48, "test", l2_cache_mb=128.0)
        g = _make_graph(
            "AlreadyParallel",
            [
                GeNode("in0", "Data", stream_id=-1),
                GeNode(
                    "op_a", "Add", stream_id=0, attrs={"_cube_vector_core_type": "AIV"}
                ),
                GeNode(
                    "op_b", "Add", stream_id=1, attrs={"_cube_vector_core_type": "AIV"}
                ),
            ],
            [GeEdge("in0", 0, "op_a", 0), GeEdge("in0", 0, "op_b", 0)],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_AIV_HDR,
                [
                    "1,0,op_a,Add,AI_VECTOR_CORE,100,100.0,8,0,0.4,0.2",
                    "1,1,op_b,Add,AI_VECTOR_CORE,100,100.0,8,0,0.4,0.2",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            m = compute_dag_metrics(g, ds, soc)
            rec = recommend_for_static_graph(g, m, soc)
            sims = rec.all_simulations
            def_sim = next(s for s in sims if s.config.label == "default")
            self.assertEqual(def_sim.required_streams, 2)
            self.assertLess(def_sim.predicted_makespan_us, 130.0)
            self.assertEqual(rec.recommended_config, "default")

    def test_p1_07_netoutput_retained_in_minidag_planning_matching_ge_adapter(self):
        soc = SocSpec("TestSoC", 24, 48, "test", l2_cache_mb=128.0)
        g = _make_graph(
            "ThreeBranchNetOut",
            [
                GeNode("in0", "Data", stream_id=-1),
                GeNode(
                    "b0", "Add", stream_id=0, attrs={"_cube_vector_core_type": "AIV"}
                ),
                GeNode(
                    "b1", "Add", stream_id=0, attrs={"_cube_vector_core_type": "AIV"}
                ),
                GeNode(
                    "b2", "Add", stream_id=0, attrs={"_cube_vector_core_type": "AIV"}
                ),
                GeNode("out0", "NetOutput", stream_id=0),
            ],
            [
                GeEdge("in0", 0, "b0", 0),
                GeEdge("in0", 0, "b1", 0),
                GeEdge("in0", 0, "b2", 0),
                GeEdge("b0", 0, "out0", 0),
                GeEdge("b1", 0, "out0", 1),
                GeEdge("b2", 0, "out0", 2),
            ],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_HDR,
                [
                    "1,0,b0,Add,AI_VECTOR_CORE,100,100.0,8,0",
                    "1,0,b1,Add,AI_VECTOR_CORE,200,100.0,8,0",
                    "1,0,b2,Add,AI_VECTOR_CORE,300,1.0,8,0",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            m = compute_dag_metrics(g, ds, soc)
            cfg = CandidateConfig("MainStream:2", "MainStream:2", "MainStream", 2)
            adv_streams, _ = _plan_multistream_dag(g, m, cfg, soc, None)

            # Build reference GE native adapter DAG directly
            ms = _import_multistream()
            ref_dag = ms.DAGGraph(g.name)
            ref_nodes = {}
            for node in g.nodes:
                dn = ref_dag.add_node(node.name, node.op_type)
                ref_nodes[node.name] = dn
                if node.attrs.get("_cube_vector_core_type") == "AIV":
                    dn.set_core_type(ms.CoreType.AIV)
                else:
                    dn.set_core_type(ms.CoreType.UNKNOWN)
                if node.stream_id == -1:
                    dn.set_node_cost(ms.NodeCost(execution_time=0.0))
                else:
                    dn.set_node_cost(ms.NodeCost(execution_time=-1.0))
            for edge in g.edges:
                ref_dag.add_edge(
                    ref_nodes[edge.src],
                    edge.src_port,
                    ref_nodes[edge.dst],
                    edge.dst_port,
                )
            with _with_soc_runtime_stub(soc):
                ref_plan = ms.plan(
                    ref_dag,
                    max_stream_num=2,
                    base_stream_id=0,
                    merge_strategy=ms.MergeStrategy.MAIN_STREAM,
                )
            for op in ("b0", "b1", "b2"):
                self.assertEqual(
                    adv_streams[op],
                    ref_plan.get_stream_id(ref_nodes[op]),
                    f"Mismatch stream for {op}",
                )

    def test_p1_08_same_stream_fifo_preserves_ge_node_order(self):
        soc = SocSpec("TestSoC", 24, 48, "test", l2_cache_mb=128.0)
        # GE node order: P, A, B, C with P -> A -> C; P/A/B on stream 0, C on stream 1
        g = _make_graph(
            "FifoOrder",
            [
                GeNode("P", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("A", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("B", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("C", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            ],
            [GeEdge("P", 0, "A", 0), GeEdge("A", 0, "C", 0)],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_HDR,
                [
                    "1,0,P,Add,AI_VECTOR_CORE,0,10.0,8,0",
                    "1,0,A,Add,AI_VECTOR_CORE,10,40.0,8,0",
                    "1,0,B,Add,AI_VECTOR_CORE,50,100.0,8,0",
                    "1,0,C,Add,AI_VECTOR_CORE,150,100.0,8,0",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            m = compute_dag_metrics(g, ds, soc)
            cfg = CandidateConfig("MainStream:2", "MainStream:2", "MainStream", 2)
            base = _simulate_schedule(
                g,
                m,
                {"P": 0, "A": 0, "B": 0, "C": 0},
                CandidateConfig("default", "default", "default", 1),
                1,
                soc,
            )
            sim = _simulate_schedule(
                g,
                m,
                {"P": 0, "A": 0, "B": 0, "C": 1},
                cfg,
                2,
                soc,
                baseline_makespan_us=base.predicted_makespan_us,
            )
            # P(10)+A(40)=50 -> B(100) and C(100) overlap -> makespan ~155us (NOT ~255us)
            self.assertLess(sim.predicted_makespan_us, 180.0)
            self.assertGreater(sim.predicted_speedup, 1.40)

    def test_p1_09_global_ranking_evaluates_union_candidates_on_all_graphs(self):
        soc = SocSpec("TestSoC", 24, 48, "test", l2_cache_mb=256.0)
        g_a = _make_graph(
            "GraphA3",
            [
                GeNode("in0", "Data", stream_id=-1),
                GeNode("a0", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("a1", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("a2", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            ],
            [
                GeEdge("in0", 0, "a0", 0),
                GeEdge("in0", 0, "a1", 0),
                GeEdge("in0", 0, "a2", 0),
            ],
        )
        g_b = _make_graph(
            "GraphB2",
            [
                GeNode("in0", "Data", stream_id=-1),
                GeNode("b0", "Add", attrs={"_cube_vector_core_type": "AIV"}),
                GeNode("b1", "Add", attrs={"_cube_vector_core_type": "AIV"}),
            ],
            [GeEdge("in0", 0, "b0", 0), GeEdge("in0", 0, "b1", 0)],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_HDR,
                [
                    "1,0,a0,Add,AI_VECTOR_CORE,0,100.0,8,0",
                    "1,0,a1,Add,AI_VECTOR_CORE,100,100.0,8,0",
                    "1,0,a2,Add,AI_VECTOR_CORE,200,100.0,8,0",
                    "2,0,b0,Add,AI_VECTOR_CORE,300,1000.0,8,0",
                    "2,0,b1,Add,AI_VECTOR_CORE,1300,1000.0,8,0",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            m_a = compute_dag_metrics(g_a, ds, soc)
            m_b = compute_dag_metrics(g_b, ds, soc)
            rec_a = recommend_for_static_graph(g_a, m_a, soc)
            rec_b = recommend_for_static_graph(g_b, m_b, soc)
            g_rec = recommend_global_config(
                [rec_a, rec_b],
                {"GraphA3": m_a, "GraphB2": m_b},
                graphs_by_name={"GraphA3": g_a, "GraphB2": g_b},
                soc=soc,
            )
            by_cfg = {r["config"]: r for r in g_rec.ranked_configs}
            self.assertIn("LoadBalance:3", by_cfg)
            self.assertIn("LoadBalance:2", by_cfg)
            self.assertLess(
                by_cfg["LoadBalance:3"]["total_predicted_makespan_us"],
                by_cfg["LoadBalance:2"]["total_predicted_makespan_us"],
            )
            self.assertEqual(g_rec.recommended_config, "LoadBalance:3")

    def test_p1_10_skill_pass_ownership_and_p2_23_symlink_realpath(self):
        advisor_root = Path(__file__).resolve().parent.parent
        skill_md = advisor_root / "skill" / "ge-multistream-advisor" / "SKILL.md"
        text = skill_md.read_text(encoding="utf-8")
        # P1.10: ownership guard before deletion
        self.assertIn("PASS_CREATED_BY_THIS_RUN", text)
        self.assertIn("严禁删除", text)
        # P2.23: symlink realpath resolution
        self.assertIn("readlink -f", text)
        with tempfile.TemporaryDirectory() as tmp:
            fake_skills = Path(tmp) / "skills"
            fake_skills.mkdir()
            link = fake_skills / "ge-multistream-advisor"
            link.symlink_to(skill_md.parent)
            resolved_skill_md = (link / "SKILL.md").resolve()
            derived_root = resolved_skill_md.parent.parent.parent
            self.assertTrue((derived_root / "ge_ms_advisor" / "cli.py").is_file())

    def test_p2_11_cross_model_same_op_name_and_short_name_collision(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_HDR,
                [
                    "1,0,MatMul,MatMul,AI_CORE,0,10.0,8,0",
                    "1,0,OnlyA,Add,AI_VECTOR_CORE,10,5.0,8,0",
                    "2,0,MatMul,MatMul,AI_CORE,20,100.0,8,0",
                    "2,0,OnlyB,Add,AI_VECTOR_CORE,120,5.0,8,0",
                    "1,0,blk0/Add,Add,AI_VECTOR_CORE,130,10.0,8,0",
                    "1,0,blk1/Add,Add,AI_VECTOR_CORE,140,50.0,8,0",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=1)
            ds_a = ds.select_for_node_names(["MatMul", "OnlyA"])
            ds_b = ds.select_for_node_names(["MatMul", "OnlyB"])
            self.assertAlmostEqual(
                ds_a.match("MatMul").median_duration_us, 10.0, places=2
            )
            self.assertAlmostEqual(
                ds_b.match("MatMul").median_duration_us, 100.0, places=2
            )
            # Colliding short name 'Add' must not silently resolve to blk1/Add
            self.assertNotIn("Add", ds_a.short_name_index)

    def test_p2_12_soc_detector_reads_ini_l2_and_no_hardcoded_chip_table(self):
        self.assertFalse(hasattr(soc_detector, "_KNOWN_SOC_TABLE"))
        self.assertFalse(hasattr(soc_detector, "_infer_l2_cache_mb"))
        with tempfile.TemporaryDirectory() as tmp:
            ini_dir = Path(tmp) / "opp/built-in/data/platform_config/Ascend910B"
            ini_dir.mkdir(parents=True)
            (ini_dir / "Ascend910B4.ini").write_text(
                "[SoCInfo]\nai_core_cnt=20\nvector_core_cnt=40\nl2_size=100663296\n",
                encoding="utf-8",
            )
            with mock.patch.dict(os.environ, {"ASCEND_HOME_PATH": tmp}):
                spec = detect_soc_spec(soc_version="Ascend910B4")
            self.assertEqual(spec.ai_core_cnt, 20)
            self.assertEqual(spec.vector_core_cnt, 40)
            self.assertAlmostEqual(spec.l2_cache_mb, 96.0, places=2)

            # Offline without INI -> l2_cache_mb is None -> l2_thrashing_risk == "unknown"
            with mock.patch.dict(os.environ, {"ASCEND_HOME_PATH": "/nonexistent_cann"}):
                spec_off = detect_soc_spec(
                    soc_version="UnknownChip", ai_core_cnt=20, vector_core_cnt=40
                )
            self.assertIsNone(spec_off.l2_cache_mb)
            g = _make_graph(
                "UnknownL2",
                [
                    GeNode("in0", "Data", stream_id=-1),
                    GeNode(
                        "m0",
                        "MatMul",
                        input_descs=[GeTensorDesc("DT_FLOAT16", [1024, 1024])],
                        attrs={"_cube_vector_core_type": "AIC"},
                    ),
                    GeNode(
                        "m1",
                        "MatMul",
                        input_descs=[GeTensorDesc("DT_FLOAT16", [1024, 1024])],
                        attrs={"_cube_vector_core_type": "AIC"},
                    ),
                ],
                [GeEdge("in0", 0, "m0", 0), GeEdge("in0", 0, "m1", 0)],
            )
            m = compute_dag_metrics(g, None, spec_off)
            sim = simulate_candidate(
                g,
                m,
                CandidateConfig("LoadBalance:2", "LoadBalance:2", "LoadBalance", 2),
                spec_off,
            )
            self.assertEqual(sim.l2_thrashing_risk, "unknown")

    def test_p2_13_cli_run_propagates_nonzero_baseline_exit_code(self):
        with tempfile.TemporaryDirectory() as tmp:
            out_dir = Path(tmp) / "out"
            script = Path(tmp) / "fail_after_dump.py"
            script.write_text(
                "\n".join(
                    [
                        "import os, sys",
                        "from pathlib import Path",
                        "d = Path(os.environ['DUMP_GRAPH_PATH'])",
                        'gtxt = \'graph { name: "G" op { name: "a" type: "Add" } }\\n\'',
                        "(d / 'ge_proto_00001_Build.txt').write_text(gtxt)",
                        "sys.exit(7)",
                    ]
                ),
                encoding="utf-8",
            )
            rc = cli_main(
                [
                    "run",
                    "--no-msprof",
                    "--command",
                    f"{sys.executable} {script}",
                    "--output-dir",
                    str(out_dir),
                ]
            )
            self.assertEqual(rc, 7)
            run_dirs = list(out_dir.glob("run_*"))
            self.assertEqual(len(run_dirs), 1)
            self.assertFalse((run_dirs[0] / "report.json").exists())

    def test_p2_14_verify_retry_failure_never_reuses_stale_summary(self):
        with tempfile.TemporaryDirectory() as tmp:
            verify_dir = Path(tmp) / "verify"
            good_driver = Path(tmp) / "good.py"
            good_driver.write_text(
                "\n".join(
                    [
                        "import json, sys",
                        "from pathlib import Path",
                        "args = sys.argv[1:]",
                        "out = Path(args[args.index('--output-dir') + 1])",
                        "run_dir = out / 'run_mock'",
                        "run_dir.mkdir(parents=True, exist_ok=True)",
                        "rows = [",
                        "    {'config': 'default', 'valid_trials': 1, 'steps': 3,",
                        "     'median_us': 100.0, 'speedup': 1.0},",
                        "    {'config': 'LoadBalance:2', 'valid_trials': 1, 'steps': 3,",
                        "     'median_us': 80.0, 'speedup': 1.25},",
                        "]",
                        "(run_dir / 'summary.json').write_text(json.dumps({'summaries': rows}))",
                    ]
                ),
                encoding="utf-8",
            )
            bad_driver = Path(tmp) / "bad.py"
            bad_driver.write_text("import sys; sys.exit(2)\n", encoding="utf-8")
            g_rec = GlobalRecommendation(
                recommended_config="LoadBalance:2",
                recommended_ge_mode="LoadBalance:2",
                requires_profiling_env=False,
                weighted_predicted_speedup=1.3,
                confidence="high",
                ranked_configs=[
                    {
                        "config": "LoadBalance:2",
                        "ge_mode": "LoadBalance:2",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.3,
                    }
                ],
                top_candidates=["LoadBalance:2"],
            )
            r1 = run_board_verification(
                "echo ok", g_rec, verify_dir, autotune_script=good_driver
            )
            self.assertTrue(r1.verified)
            self.assertAlmostEqual(r1.winner_speedup, 1.25, places=2)

            r2 = run_board_verification(
                "echo ok", g_rec, verify_dir, autotune_script=bad_driver
            )
            self.assertFalse(r2.verified)
            self.assertEqual(r2.winner_label, "default")
            self.assertAlmostEqual(r2.winner_speedup, 1.0, places=2)

    def test_p2_15_mismatch_pairs_same_graph_and_stage_zero_event_delta(self):
        g_a = _make_graph("GraphA", [GeNode("op1", "Add")], [], stage_name="Build")
        send_nodes = [GeNode(f"s{i}", "Send") for i in range(10)]
        g_b = _make_graph("GraphB", send_nodes, [], stage_name="Build")
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_HDR,
                ["1,0,op1,Add,AI_VECTOR_CORE,0,100.0,8,0"],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            # Mismatched graph names must NOT subtract events
            diag_diff = diagnose_post_verify_mismatch(
                "LoadBalance:2", ds, ds, baseline_graph=g_a, candidate_graph=g_b
            )
            self.assertEqual(diag_diff.extra_event_node_delta, 0)
            codes = {c.code for c in diag_diff.root_causes}
            self.assertNotIn("EXTRA_MEMORY_OR_SYNC_OVERHEAD", codes)

            # Same GE auto-timestamped default graph across runs MUST pair
            g_ts1 = _make_graph(
                "domi_default_20261210093823_0",
                [GeNode("op1", "Add")],
                [],
                stage_name="Build",
            )
            g_ts2 = _make_graph(
                "domi_default_20261210094111_0",
                [GeNode("op1", "Add")] + send_nodes,
                [],
                stage_name="Build",
            )
            diag_same = diagnose_post_verify_mismatch(
                "cv", ds, ds, baseline_graph=g_ts1, candidate_graph=g_ts2
            )
            self.assertEqual(diag_same.extra_event_node_delta, 10)
            # Different graph index under domi_default must still NOT pair
            g_ts_other = _make_graph(
                "domi_default_20261210094111_1", send_nodes, [], stage_name="Build"
            )
            diag_other = diagnose_post_verify_mismatch(
                "cv", ds, ds, baseline_graph=g_ts1, candidate_graph=g_ts_other
            )
            self.assertEqual(diag_other.extra_event_node_delta, 0)
            # Realized gain ratio returns None when predicted gain < 1% (avoids -4614% blow-up)
            self.assertIsNone(_compute_realized_gain_ratio(0.9631, 1.0008, 1.0008))

    def test_p2_16_batch_timeout_accounts_for_implicit_default(self):
        with tempfile.TemporaryDirectory() as tmp:
            # Sleeps 0.45s per config -> 2 configs (default + cand) = 0.90s, but test 0.65s each = 1.3s > timeout=1s
            slow_driver = Path(tmp) / "slow_driver.py"
            slow_driver.write_text(
                "\n".join(
                    [
                        "import json, sys, time",
                        "from pathlib import Path",
                        "args = sys.argv[1:]",
                        "out = Path(args[args.index('--output-dir') + 1])",
                        "cfgs = args[args.index('--configs') + 1].split(',')",
                        "if 'default' not in cfgs:",
                        "    cfgs = ['default'] + cfgs",
                        "time.sleep(0.65 * len(cfgs))",
                        "run_dir = out / 'run_mock'",
                        "run_dir.mkdir(parents=True, exist_ok=True)",
                        "rows = [",
                        "    {'config': c, 'valid_trials': 1, 'steps': 3,",
                        "     'median_us': 100.0 if c == 'default' else 80.0,",
                        "     'speedup': 1.0 if c == 'default' else 1.25}",
                        "    for c in cfgs",
                        "]",
                        "(run_dir / 'summary.json').write_text(json.dumps({'summaries': rows}))",
                    ]
                ),
                encoding="utf-8",
            )
            g_rec = GlobalRecommendation(
                recommended_config="LoadBalance:2",
                recommended_ge_mode="LoadBalance:2",
                requires_profiling_env=False,
                weighted_predicted_speedup=1.3,
                confidence="high",
                ranked_configs=[
                    {
                        "config": "LoadBalance:2",
                        "ge_mode": "LoadBalance:2",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.3,
                    }
                ],
                top_candidates=["LoadBalance:2"],
            )
            rep = run_board_verification(
                "echo ok",
                g_rec,
                Path(tmp) / "verify",
                autotune_script=slow_driver,
                repeat=1,
                timeout=1,
            )
            self.assertTrue(rep.verified)
            self.assertEqual(rep.winner_label, "LoadBalance:2")

    def test_p2_17_early_stop_preserves_mandatory_extra_config_on_overlap(self):
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / "driver.py"
            driver.write_text(
                "\n".join(
                    [
                        "import json, sys",
                        "from pathlib import Path",
                        "args = sys.argv[1:]",
                        "out = Path(args[args.index('--output-dir') + 1])",
                        "cfgs = args[args.index('--configs') + 1].split(',')",
                        "if 'default' not in cfgs:",
                        "    cfgs = ['default'] + cfgs",
                        "run_dir = out / 'run_mock'",
                        "run_dir.mkdir(parents=True, exist_ok=True)",
                        "rows = []",
                        "for c in cfgs:",
                        "    med = 100.0 if c == 'default' else (70.0 if c == 'LoadBalance:2' else 80.0)",
                        "    rows.append(",
                        "        {'config': c, 'valid_trials': 1, 'steps': 3,",
                        "         'median_us': med, 'speedup': 100.0 / med}",
                        "    )",
                        "(run_dir / 'summary.json').write_text(json.dumps({'summaries': rows}))",
                    ]
                ),
                encoding="utf-8",
            )
            g_rec = GlobalRecommendation(
                recommended_config="LoadBalance:2",
                recommended_ge_mode="LoadBalance:2",
                requires_profiling_env=False,
                weighted_predicted_speedup=1.40,
                confidence="high",
                ranked_configs=[
                    {
                        "config": "LoadBalance:2",
                        "ge_mode": "LoadBalance:2",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.40,
                    },
                    {
                        "config": "cv",
                        "ge_mode": "cv",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.30,
                    },
                    {
                        "config": "MainStream:4",
                        "ge_mode": "MainStream:4",
                        "use_profiling": False,
                        "weighted_predicted_speedup": 1.25,
                    },
                ],
                top_candidates=["LoadBalance:2", "cv", "MainStream:4"],
            )
            rep = run_board_verification(
                "echo ok",
                g_rec,
                Path(tmp) / "verify",
                verify_top_k=3,
                extra_configs=[
                    CandidateConfig("cv", "cv", "cv", 2, source="user_extra")
                ],
                autotune_script=driver,
                early_stop=True,
                early_stop_ratio=0.80,
                early_stop_min_speedup=1.10,
            )
            self.assertTrue(rep.early_stopped)
            tested_labels = {e.label for e in rep.entries}
            self.assertIn("cv", tested_labels)
            self.assertIn("MainStream:4", rep.skipped_candidates)
            self.assertNotIn("cv", rep.skipped_candidates)

    def test_p2_18_verifier_honors_custom_min_speedup_threshold(self):
        # High threshold 1.20 prunes 1.17x candidate
        g_hi = GlobalRecommendation(
            recommended_config="default",
            recommended_ge_mode="default",
            requires_profiling_env=False,
            weighted_predicted_speedup=1.0,
            confidence="high",
            min_speedup=1.20,
            ranked_configs=[
                {
                    "config": "LoadBalance:2",
                    "ge_mode": "LoadBalance:2",
                    "use_profiling": False,
                    "weighted_predicted_speedup": 1.17,
                }
            ],
            top_candidates=[],
        )
        self.assertEqual(
            [
                c.config.label
                for c in build_verification_candidates(g_hi, verify_top_k=3)
            ],
            ["default"],
        )

        # Low threshold 1.02 retains 1.03x candidate
        g_lo = GlobalRecommendation(
            recommended_config="LoadBalance:2",
            recommended_ge_mode="LoadBalance:2",
            requires_profiling_env=False,
            weighted_predicted_speedup=1.03,
            confidence="high",
            min_speedup=1.02,
            ranked_configs=[
                {
                    "config": "LoadBalance:2",
                    "ge_mode": "LoadBalance:2",
                    "use_profiling": False,
                    "weighted_predicted_speedup": 1.03,
                }
            ],
            top_candidates=["LoadBalance:2"],
        )
        cands = build_verification_candidates(g_lo, verify_top_k=3)
        self.assertEqual([c.config.label for c in cands], ["default", "LoadBalance:2"])

    def test_p2_19_cv_split_requires_compile_attr_not_profiling_task_type(self):
        soc = SocSpec("TestSoC", 24, 48, "test", l2_cache_mb=128.0)
        g = _make_graph(
            "NoCompileAttr",
            [
                GeNode("in0", "Data", stream_id=-1),
                GeNode("mm0", "MatMul", stream_id=0),
                GeNode("add0", "Add", stream_id=0),
            ],
            [GeEdge("in0", 0, "mm0", 0), GeEdge("in0", 0, "add0", 0)],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_HDR,
                [
                    "1,0,mm0,MatMul,AI_CORE,0,100.0,8,0",
                    "1,0,add0,Add,AI_VECTOR_CORE,100,100.0,8,0",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            m = compute_dag_metrics(g, ds, soc)
            sim = simulate_candidate(g, m, CandidateConfig("cv", "cv", "cv", 2), soc)
            self.assertEqual(sim.required_streams, 1)
            self.assertLessEqual(sim.predicted_speedup, 1.01)

    def test_p2_20_mix_aic_and_aiv_auto_enumerates_cv(self):
        soc = SocSpec("TestSoC", 24, 48, "test", l2_cache_mb=128.0)
        g = _make_graph(
            "MixAicAndAiv",
            [
                GeNode("in0", "Data", stream_id=-1),
                GeNode(
                    "mix0",
                    "MatMul",
                    stream_id=0,
                    attrs={"_cube_vector_core_type": "MIX_AIC"},
                ),
                GeNode(
                    "aiv0",
                    "Add",
                    stream_id=0,
                    attrs={"_cube_vector_core_type": "AIV"},
                ),
            ],
            [GeEdge("in0", 0, "mix0", 0), GeEdge("in0", 0, "aiv0", 0)],
        )
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_HDR,
                [
                    "1,0,mix0,MatMul,MIX_AIC,0,100.0,8,0",
                    "1,0,aiv0,Add,AI_VECTOR_CORE,100,100.0,8,0",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            m = compute_dag_metrics(g, ds, soc)
            rec = recommend_for_static_graph(g, m, soc)
            labels = [s.config.label for s in rec.all_simulations]
            self.assertIn("cv", labels)
            cv_sim = next(s for s in rec.all_simulations if s.config.label == "cv")
            self.assertEqual(cv_sim.required_streams, 2)
            self.assertGreater(cv_sim.predicted_speedup, 1.50)

    def test_p2_21_numeric_step_id_selects_step_10_over_step_9(self):
        with tempfile.TemporaryDirectory() as tmp:
            p = _write_csv(
                tmp,
                "op_summary.csv",
                _OP_SUM_STEP_HDR,
                [
                    "1,9,0,op0,Add,AI_VECTOR_CORE,100,100.0,8,0",
                    "1,10,0,op0,Add,AI_VECTOR_CORE,300,20.0,8,0",
                ],
            )
            ds = parse_profiling_csv(p, drop_first=0)
            steady = select_steady_step_records(ds.records)
            self.assertEqual(len(steady), 1)
            self.assertEqual(steady[0].step_id, "10")
            self.assertAlmostEqual(steady[0].duration_us, 20.0, places=2)

    def test_p2_22_missing_stream_id_reports_unknown_not_no_stream_split(self):
        with tempfile.TemporaryDirectory() as tmp:
            p_base = _write_csv(
                tmp,
                "base_kernel_details.csv",
                "Name,Type,Accelerator Core,Start Time(us),Duration(us),Wait Time(us),Block Dim",
                [
                    "op0,Add,AI_VECTOR_CORE,0,100.0,0,8",
                    "op1,Add,AI_VECTOR_CORE,100,100.0,0,8",
                ],
            )
            p_cand = _write_csv(
                tmp,
                "cand_kernel_details.csv",
                "Name,Type,Accelerator Core,Start Time(us),Duration(us),Wait Time(us),Block Dim",
                [
                    "op0,Add,AI_VECTOR_CORE,0,100.0,0,8",
                    "op1,Add,AI_VECTOR_CORE,10,100.0,0,8",
                ],
            )
            ds_base = parse_profiling_csv(p_base, drop_first=0)
            ds_cand = parse_profiling_csv(p_cand, drop_first=0)
            self.assertFalse(ds_base.has_stream_id)
            self.assertFalse(ds_cand.has_stream_id)
            diag = diagnose_post_verify_mismatch(
                "LoadBalance:2", ds_base, ds_cand, actual_speedup_override=1.0
            )
            self.assertEqual(diag.parallel_status, "UNKNOWN_NO_STREAM_ID")
            codes = {c.code for c in diag.root_causes}
            self.assertIn("STREAM_ID_UNAVAILABLE", codes)
            self.assertNotIn("NO_STREAM_SPLIT", codes)


if __name__ == "__main__":
    unittest.main()
