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

"""Tests for op_summary.csv & kernel_details.csv parser and multistream CSV export."""

import sys
import tempfile
import unittest
from pathlib import Path

from ge_ms_advisor.parsers.profiling_parser import (
    export_minidag_profiling_csv,
    parse_profiling_csv,
)


class TestProfilingParser(unittest.TestCase):
    def test_truncated_last_step_is_not_a_full_steady_window(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "op_summary.csv"
            rows = ["Op Name,Task Start Time(us),Task Duration(us)"]
            for base, count, duration in ((0, 3, 30), (1000, 3, 10), (2000, 2, 40)):
                for i in range(count):
                    rows.append(f"op{i},{base + i * duration},{duration}")
            path.write_text("\n".join(rows), encoding="utf-8")
            dataset = parse_profiling_csv(path)
            self.assertEqual(dataset.total_wall_us, 30)
            self.assertEqual(dataset.sum_kernel_duration_us, 30)

    def test_zero_start_is_timed_but_missing_start_is_not(self):
        headers = (
            "Op Name,Task Start Time(us),Task Duration(us)",
            "Name,Start Time(us),Duration(us)",
        )
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "profile.csv"
            for header in headers:
                with self.subTest(header=header):
                    path.write_text(
                        header + "\nfirst,0,20\nsecond,30,10\nuntimed,,100\n",
                        encoding="utf-8",
                    )
                    ds = parse_profiling_csv(path)
                    self.assertEqual(ds.total_wall_us, 40.0)
                    self.assertEqual(ds.bubble_us, 10.0)
                    self.assertEqual(ds.match("untimed").median_duration_us, 100.0)

    def test_parse_op_summary_and_export_for_multistream(self):
        csv_content = (
            "Model ID,Task ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Task Wait Time(us),Block Num,Mix Block Num,"
            "aic_mac_ratio,aic_mte2_ratio,aiv_vec_ratio,aiv_mte2_ratio\n"
            "1,1,0,layer0/mm_a,MatMul,AI_CORE,1000.0,150.0,0.0,12,0,0.7,0.3,,\n"
            "1,2,0,layer0/mm_a,MatMul,AI_CORE,2000.0,100.0,0.0,12,0,0.75,0.25,,\n"
            "1,3,0,layer0/mm_a,MatMul,AI_CORE,3000.0,102.0,0.0,12,0,0.75,0.25,,\n"
            "1,4,0,layer0/add_b,Add,AI_VECTOR_CORE,3120.0,40.0,2.0,16,0,,,0.4,0.85\n"
            "1,5,0,layer0/mix_c,Fused,MIX_AIC,3170.0,60.0,0.0,8,16,0.5,0.4,0.3,0.4\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "op_summary_0.csv"
            src.write_text(csv_content, encoding="utf-8")
            ds = parse_profiling_csv(src, drop_first=1)
            self.assertEqual(ds.source_format, "op_summary")

            mm = ds.match("layer0/mm_a")
            self.assertIsNotNone(mm)
            # First warmup sample (150us) dropped; median of (100, 102) = 101
            self.assertAlmostEqual(mm.median_duration_us, 101.0, places=2)
            self.assertEqual(mm.cube_block_num, 12)
            self.assertEqual(mm.vec_block_num, 0)

            # Short-name fallback works
            add = ds.match("other_prefix/add_b")
            self.assertIsNotNone(add)
            self.assertEqual(add.vec_block_num, 16)
            self.assertAlmostEqual(add.max_mte2_ratio, 0.85, places=2)

            mix = ds.match("layer0/mix_c")
            self.assertEqual(mix.cube_block_num, 8)
            self.assertEqual(mix.vec_block_num, 16)

            # Export clean CSV and verify graph-autofusion/multistream parses it cleanly if available
            out_csv = export_minidag_profiling_csv(ds, Path(tmp) / "clean.csv")
            import os

            env_af = os.environ.get("MULTISTREAM_PKG_PATH", "").strip()
            candidate_roots = [Path(env_af)] if env_af else []
            candidate_roots.append(
                Path(__file__).resolve().parents[4] / "graph-autofusion"
            )
            for cand in candidate_roots:
                if (cand / "multistream" / "__init__.py").is_file() and str(
                    cand
                ) not in sys.path:
                    sys.path.insert(0, str(cand))
            try:
                from multistream.algorithm.profiling import parse as ms_parse
            except ImportError:
                return

            parsed_ms = ms_parse(str(out_csv))
            self.assertIn("layer0/mm_a", parsed_ms)
            self.assertAlmostEqual(
                parsed_ms["layer0/mm_a"].execution_time, 101.0, places=1
            )

    def test_parse_kernel_details_format(self):
        csv_content = (
            "Step Id,Name,Type,Accelerator Core,Start Time(us),Duration(us),Wait Time(us),"
            "Block Dim,Mix Block Dim,Stream ID,aiv_mte2_ratio\n"
            "0,op_0,Add,AI_VECTOR_CORE,100.0,30.0,0.0,8,0,1,0.6\n"
            "1,op_0,Add,AI_VECTOR_CORE,500.0,20.0,0.0,8,0,1,0.6\n"
            "1,op_1,Mul,AI_VECTOR_CORE,560.0,20.0,0.0,8,0,1,0.7\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "kernel_details.csv"
            src.write_text(csv_content, encoding="utf-8")
            ds = parse_profiling_csv(src, drop_first=1)
            self.assertEqual(ds.source_format, "kernel_details")
            self.assertAlmostEqual(ds.match("op_0").median_duration_us, 20.0, places=2)
            # Step 1 window: [500, 520] and [560, 580] -> wall=80, busy=40, bubble=40 (50%)
            self.assertAlmostEqual(ds.total_wall_us, 80.0, places=2)
            self.assertAlmostEqual(ds.bubble_ratio, 0.5, places=2)

    def test_op_summary_filters_non_model_and_segments_steady_step(self):
        # Multi-step op_summary without Step ID + stray framework task (Model ID=4294967295)
        csv_content = (
            "Model ID,Task ID,Stream ID,Op Name,OP Type,Task Type,Task Start Time(us),"
            "Task Duration(us),Task Wait Time(us),Block Num,Mix Block Num,"
            "aic_mac_ratio,aic_mte2_ratio,aiv_vec_ratio,aiv_mte2_ratio\n"
            # Stray framework task far away on stream 42
            "4294967295,1,42,init_op,MemSet,AI_VECTOR_CORE,100.0,50.0,0.0,1,0,,,0.1,0.1\n"
            # Step 0 (warmup): [10000, 10060]
            "1,2,0,op_a,Add,AI_VECTOR_CORE,10000.0,30.0,0.0,8,0,,,0.5,0.2\n"
            "1,3,0,op_b,Mul,AI_VECTOR_CORE,10030.0,30.0,0.0,8,0,,,0.5,0.2\n"
            # Step 1 (steady): [20000, 20045] (5us gap between op_a and op_b -> wall=45, busy=40)
            "1,4,0,op_a,Add,AI_VECTOR_CORE,20000.0,20.0,0.0,8,0,,,0.5,0.2\n"
            "1,5,0,op_b,Mul,AI_VECTOR_CORE,20025.0,20.0,0.0,8,0,,,0.5,0.2\n"
            # Step 2 (steady): [30000, 30045]
            "1,6,0,op_a,Add,AI_VECTOR_CORE,30000.0,20.0,0.0,8,0,,,0.5,0.2\n"
            "1,7,0,op_b,Mul,AI_VECTOR_CORE,30025.0,20.0,0.0,8,0,,,0.5,0.2\n"
        )
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "op_summary_0.csv"
            src.write_text(csv_content, encoding="utf-8")
            ds = parse_profiling_csv(src, drop_first=1)
            # Non-model task filtered out when model records exist
            self.assertEqual(ds.distinct_stream_ids, [0])
            # Single-step steady window wall is 45us (NOT ~20,000us multi-step span!)
            self.assertAlmostEqual(ds.total_wall_us, 45.0, places=2)
            self.assertAlmostEqual(ds.bubble_ratio, 5.0 / 45.0, places=3)


if __name__ == "__main__":
    unittest.main()
