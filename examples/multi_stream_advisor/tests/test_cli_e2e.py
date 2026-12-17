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

"""End-to-end tests for CLI subcommands: analyze, run + --verify + --extra-configs, diagnose-mismatch."""

import json
import sys
import tempfile
import unittest
from pathlib import Path

from ge_ms_advisor.cli import main as cli_main
from ge_ms_advisor.verification import build_verification_candidates
from ge_ms_advisor.analysis import GlobalRecommendation, parse_candidate_config


STATIC_PROTO = """
graph {
  name: "StaticMultiBranch"
  op { name: "in0" type: "Data" stream_id: 0 }
  op { name: "b0_1" type: "Add" input: "in0:0" stream_id: 0 attr { key: "_cube_vector_core_type" value { s: "AIV" } } }
  op { name: "b0_2" type: "Mul" input: "b0_1:0" stream_id: 0 attr { key: "_cube_vector_core_type" value { s: "AIV" } } }
  op { name: "b1_1" type: "Add" input: "in0:0" stream_id: 0 attr { key: "_cube_vector_core_type" value { s: "AIV" } } }
  op { name: "b1_2" type: "Mul" input: "b1_1:0" stream_id: 0 attr { key: "_cube_vector_core_type" value { s: "AIV" } } }
  op {
    name: "join" type: "Add" input: "b0_2:0" input: "b1_2:0" stream_id: 0
    attr { key: "_cube_vector_core_type" value { s: "AIV" } }
  }
}
"""

DYNAMIC_PROTO = """
graph {
  name: "DynamicSubModel"
  op {
    name: "d_in"
    type: "Data"
    output_desc { dtype: DT_FLOAT shape { dim: -1 dim: 128 } layout: "ND" }
  }
  op {
    name: "d_op" type: "Relu" input: "d_in:0" stream_id: 0
    attr { key: "_cube_vector_core_type" value { s: "AIV" } }
  }
}
"""

SAMPLE_PROF = (
    "Model ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
    "Task Duration(us),Block Num,Mix Block Num,aiv_mte2_ratio\n"
    "1,0,b0_1,Add,AI_VECTOR_CORE,100,100.0,8,0,0.2\n"
    "1,0,b0_2,Mul,AI_VECTOR_CORE,200,100.0,8,0,0.2\n"
    "1,0,b1_1,Add,AI_VECTOR_CORE,300,100.0,8,0,0.2\n"
    "1,0,b1_2,Mul,AI_VECTOR_CORE,400,100.0,8,0,0.2\n"
    "1,0,join,Add,AI_VECTOR_CORE,500,20.0,8,0,0.2\n"
    "2,0,d_op,Relu,AI_VECTOR_CORE,600,50.0,8,0,0.2\n"
)


class TestCliE2E(unittest.TestCase):
    def test_build_verification_candidates_merge_and_dedup(self):
        g_rec = GlobalRecommendation(
            recommended_config="LoadBalance:2",
            recommended_ge_mode="LoadBalance:2",
            requires_profiling_env=False,
            weighted_predicted_speedup=1.6,
            confidence="high",
            ranked_configs=[
                {"config": "LoadBalance:2", "weighted_predicted_speedup": 1.6},
                {"config": "MainStream:2", "weighted_predicted_speedup": 1.5},
                {"config": "LoadBalance:2+prof", "weighted_predicted_speedup": 1.4},
                {"config": "default", "weighted_predicted_speedup": 1.0},
            ],
        )
        extras = [
            parse_candidate_config("MainStream:2"),  # duplicate of recommended#2
            parse_candidate_config("cv"),
            parse_candidate_config("LoadBalance:4+prof"),
        ]
        cands = build_verification_candidates(
            g_rec, verify_top_k=2, extra_configs=extras
        )
        labels = [c.config.label for c in cands]
        origins = [c.origin for c in cands]
        self.assertEqual(
            labels,
            ["default", "LoadBalance:2", "MainStream:2", "cv", "LoadBalance:4+prof"],
        )
        self.assertEqual(
            origins,
            ["baseline", "recommended#1", "recommended#2", "user_extra", "user_extra"],
        )

    def test_analyze_explicit_profile_must_be_a_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            graph = root / "ge_proto_00001_Build.txt"
            graph.write_text(STATIC_PROTO, encoding="utf-8")
            output = root / "out"
            args = [
                "analyze",
                "--dump-dir",
                str(graph),
                "--soc",
                "Ascend910B2",
                "--output-dir",
                str(output),
            ]
            for path in (root / "missing.csv", root):
                with self.subTest(path=path):
                    self.assertNotEqual(
                        cli_main(args + ["--profiling-csv", str(path)]), 0
                    )
            self.assertFalse(list(output.glob("run_*/report.json")))
            self.assertEqual(cli_main(args), 0)

    def test_report_inputs_survive_a_change_of_working_directory(self):
        import os

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dump = root / "ge_proto_00010_Build.txt"
            dump.write_text(STATIC_PROTO, encoding="utf-8")
            profile = root / "op_summary.csv"
            profile.write_text(SAMPLE_PROF, encoding="utf-8")
            original = Path.cwd()
            try:
                os.chdir(root)
                rc = cli_main(
                    [
                        "analyze",
                        "--dump-dir",
                        dump.name,
                        "--profiling-csv",
                        profile.name,
                        "--soc",
                        "Ascend910B2",
                        "--output-dir",
                        "out",
                    ]
                )
            finally:
                os.chdir(original)
            self.assertEqual(rc, 0)
            report = next(root.glob("out/run_*/report.json"))
            data = json.loads(report.read_text(encoding="utf-8"))
            self.assertEqual(Path(data["profiling_source"]), profile.resolve())
            self.assertEqual(
                Path(data["graphs"][0]["primary_proto_path"]), dump.resolve()
            )
            self.assertEqual(
                Path(data["clean_profiling_csv"]),
                report.resolve().parent / "analysis/op_profile_clean.csv",
            )

    def test_cli_analyze_multi_graph_offline(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dump_dir = root / "dumps"
            dump_dir.mkdir()
            (dump_dir / "ge_proto_00010_Build.txt").write_text(
                STATIC_PROTO, encoding="utf-8"
            )
            (dump_dir / "ge_proto_00020_ComputeGraphBeforeLowering.txt").write_text(
                DYNAMIC_PROTO, encoding="utf-8"
            )
            prof_csv = root / "op_summary.csv"
            prof_csv.write_text(SAMPLE_PROF, encoding="utf-8")
            out_dir = root / "out"

            rc = cli_main(
                [
                    "analyze",
                    "--dump-dir",
                    str(dump_dir),
                    "--profiling-csv",
                    str(prof_csv),
                    "--soc",
                    "Ascend910B2",
                    "--extra-configs",
                    "MainStream:2,cv",
                    "--output-dir",
                    str(out_dir),
                ]
            )
            self.assertEqual(rc, 0)
            run_dirs = list(out_dir.glob("run_*"))
            self.assertEqual(len(run_dirs), 1)
            run_dir = run_dirs[0]
            self.assertTrue((run_dir / "report.json").is_file())
            self.assertTrue((run_dir / "report.md").is_file())
            self.assertTrue((run_dir / "analysis" / "parsed_graphs.json").is_file())
            self.assertTrue((run_dir / "analysis" / "multistream_sim.json").is_file())
            self.assertTrue((run_dir / "analysis" / "bottlenecks.json").is_file())
            self.assertTrue((run_dir / "analysis" / "op_profile_clean.csv").is_file())

            report = json.loads((run_dir / "report.json").read_text(encoding="utf-8"))
            self.assertEqual(len(report["graphs"]), 2)
            by_name = {g["graph_name"]: g for g in report["graphs"]}
            self.assertFalse(by_name["StaticMultiBranch"]["is_dynamic"])
            self.assertTrue(by_name["DynamicSubModel"]["is_dynamic"])
            self.assertNotEqual(
                by_name["StaticMultiBranch"]["recommendation"]["recommended_config"],
                "default",
            )
            self.assertEqual(
                by_name["DynamicSubModel"]["recommendation"]["recommended_config"],
                "default",
            )

    def test_local_collection_isolates_inherited_dump_path(self):
        import os
        from unittest.mock import patch

        from ge_ms_advisor.collectors import LocalCollector

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            script = root / "dump.py"
            script.write_text(
                "import os\n"
                "from pathlib import Path\n"
                "path = os.getenv('NPU_COLLECT_PATH', os.environ['DUMP_GRAPH_PATH'])\n"
                "Path(path, 'ge_proto_00001_Build.txt').touch()\n",
                encoding="utf-8",
            )
            collector = LocalCollector(
                f'"{sys.executable}" "{script}"', use_msprof=False
            )
            with patch.dict(os.environ, {"NPU_COLLECT_PATH": str(root)}):
                artifact = collector.collect(root / "baseline")
                self.assertEqual(os.environ["NPU_COLLECT_PATH"], str(root))
            self.assertEqual(artifact.exit_code, 0)
            self.assertEqual(len(artifact.proto_files), 1)
            self.assertEqual(artifact.proto_files[0].parent, artifact.dump_dir)

    def test_cli_run_with_mock_collect_and_verify_extra_configs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Mock user script that writes ge_proto into DUMP_GRAPH_PATH
            user_script = root / "user_app.py"
            user_script.write_text(
                "import os\n"
                "from pathlib import Path\n"
                "dump_dir = Path(os.environ['DUMP_GRAPH_PATH'])\n"
                "dump_dir.mkdir(parents=True, exist_ok=True)\n"
                f"(dump_dir / 'ge_proto_00001_Build.txt').write_text({STATIC_PROTO!r}, encoding='utf-8')\n",
                encoding="utf-8",
            )

            # Mock ge_ms_autotune.py writing summary.json
            mock_autotune = root / "mock_autotune.py"
            mock_autotune.write_text(
                "import argparse, json, os\n"
                "from pathlib import Path\n"
                "p = argparse.ArgumentParser()\n"
                "p.add_argument('--mode')\n"
                "p.add_argument('--run-command')\n"
                "p.add_argument('--configs')\n"
                "p.add_argument('--repeat', type=int)\n"
                "p.add_argument('--drop-first', type=int)\n"
                "p.add_argument('--min-steps', type=int)\n"
                "p.add_argument('--timeout', type=int)\n"
                "p.add_argument('--output-dir')\n"
                "args = p.parse_args()\n"
                "out = Path(args.output_dir) / 'run_mock'\n"
                "out.mkdir(parents=True, exist_ok=True)\n"
                "rows = []\n"
                "for cfg in args.configs.split(','):\n"
                "    med = 400.0 if cfg == 'default' else (240.0 if cfg == 'MainStream:2' else 280.0)\n"
                "    rows.append({'config': cfg, 'trials': args.repeat, 'valid_trials': args.repeat,\n"
                "                 'steps': 15, 'mean_us': med, 'median_us': med, 'p90_us': med+5,\n"
                "                 'cv': 0.01, 'speedup': 400.0/med, 'verdict': 'improvement', 'reasons': ''})\n"
                "(out / 'summary.json').write_text(json.dumps({'summaries': rows}), encoding='utf-8')\n",
                encoding="utf-8",
            )

            out_dir = root / "out"
            rc = cli_main(
                [
                    "run",
                    "--command",
                    f"{sys.executable} {user_script}",
                    "--no-msprof",
                    "--soc",
                    "Ascend910B2",
                    "--verify",
                    "--verify-top-k",
                    "1",
                    "--extra-configs",
                    "MainStream:2,cv",
                    "--autotune-script",
                    str(mock_autotune),
                    "--output-dir",
                    str(out_dir),
                ]
            )
            self.assertEqual(rc, 0)
            run_dir = list(out_dir.glob("run_*"))[0]
            report = json.loads((run_dir / "report.json").read_text(encoding="utf-8"))
            verify = report["verification"]
            self.assertTrue(verify["executed"])
            # MainStream:2 had lowest mock median (240us vs 280us vs 400us) -> selected as winner!
            self.assertEqual(verify["winner_label"], "MainStream:2")
            self.assertAlmostEqual(verify["winner_speedup"], 400.0 / 240.0, places=2)
            self.assertFalse(verify["rolled_back_to_default"])

            md_text = (run_dir / "report.md").read_text(encoding="utf-8")
            self.assertIn("上板验证实测结果", md_text)
            self.assertIn("MainStream:2", md_text)

    def test_verify_early_stop_and_threshold_audit(self):
        from ge_ms_advisor.verification import run_board_verification

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            # Mock autotune script that records invocation counts and returns controllable medians
            mock_autotune = root / "mock_autotune_es.py"
            mock_autotune.write_text(
                "import argparse, json, os\n"
                "from pathlib import Path\n"
                "p = argparse.ArgumentParser()\n"
                "p.add_argument('--mode')\n"
                "p.add_argument('--run-command')\n"
                "p.add_argument('--configs')\n"
                "p.add_argument('--repeat', type=int)\n"
                "p.add_argument('--drop-first', type=int)\n"
                "p.add_argument('--min-steps', type=int)\n"
                "p.add_argument('--timeout', type=int)\n"
                "p.add_argument('--output-dir')\n"
                "args = p.parse_args()\n"
                "out = Path(args.output_dir) / 'run_mock'\n"
                "out.mkdir(parents=True, exist_ok=True)\n"
                "scenario = args.run_command\n"
                "rows = []\n"
                "for cfg in args.configs.split(','):\n"
                "    if cfg == 'default':\n"
                "        med = 400.0\n"
                "    elif scenario == 'fast_hit':\n"
                "        med = 320.0 if cfg == 'LoadBalance:2' else 310.0\n"
                "    else:\n"
                "        # Real 1.15x vs predicted 1.25x -> 60% realized (<80%)\n"
                "        med = 347.8 if cfg == 'LoadBalance:2' else 360.0\n"
                "    rows.append({'config': cfg, 'trials': args.repeat, 'valid_trials': args.repeat,\n"
                "                 'steps': 15, 'mean_us': med, 'median_us': med, 'p90_us': med+2,\n"
                "                 'cv': 0.01, 'speedup': 400.0/med, 'verdict': 'improvement', 'reasons': ''})\n"
                "(out / 'summary.json').write_text(json.dumps({'summaries': rows}), encoding='utf-8')\n",
                encoding="utf-8",
            )
            g_rec = GlobalRecommendation(
                recommended_config="LoadBalance:2",
                recommended_ge_mode="LoadBalance:2",
                requires_profiling_env=False,
                weighted_predicted_speedup=1.25,
                confidence="high",
                top_candidates=["LoadBalance:2", "LoadBalance:4", "cv"],
                ranked_configs=[
                    {"config": "LoadBalance:2", "weighted_predicted_speedup": 1.25},
                    {"config": "LoadBalance:4", "weighted_predicted_speedup": 1.22},
                    {"config": "cv", "weighted_predicted_speedup": 1.12},
                    {"config": "default", "weighted_predicted_speedup": 1.0},
                ],
            )

            # 1) Top-1 realizes 100% of predicted 1.25x gain -> early-stop at step 1
            rep_hit = run_board_verification(
                "fast_hit",
                g_rec,
                root / "v_hit",
                verify_top_k=3,
                autotune_script=mock_autotune,
                early_stop=True,
                early_stop_ratio=0.80,
            )
            self.assertTrue(rep_hit.executed)
            self.assertTrue(rep_hit.early_stopped)
            self.assertEqual(rep_hit.early_stop_config, "LoadBalance:2")
            self.assertEqual(rep_hit.skipped_candidates, ["LoadBalance:4", "cv"])
            self.assertEqual(rep_hit.early_stop_audit["status"], "optimal_early_stop")
            tested_labels = {e.label for e in rep_hit.entries}
            self.assertEqual(tested_labels, {"default", "LoadBalance:2"})

            # 2) Top-1 achieves 1.15x (60% of 1.25x) -> exhausts Top-3 & audits ratio as too strict
            rep_strict = run_board_verification(
                "too_strict",
                g_rec,
                root / "v_strict",
                verify_top_k=3,
                autotune_script=mock_autotune,
                early_stop=True,
                early_stop_ratio=0.80,
            )
            self.assertTrue(rep_strict.executed)
            self.assertFalse(rep_strict.early_stopped)
            self.assertEqual(
                rep_strict.early_stop_audit["status"], "too_strict_missed_early_stop"
            )
            self.assertLess(rep_strict.early_stop_audit["recommended_ratio"], 0.80)


if __name__ == "__main__":
    unittest.main()
