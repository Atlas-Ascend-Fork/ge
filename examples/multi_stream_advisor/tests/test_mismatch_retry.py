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

import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from ge_ms_advisor.analysis.recommender import GlobalRecommendation
from ge_ms_advisor.parsers.profiling_parser import parse_profiling_csv
from ge_ms_advisor.verification import board_verifier as verifier


class MismatchRetryTest(unittest.TestCase):
    @patch("ge_ms_advisor.collectors.local_collector.shutil.which", return_value=None)
    def test_retry_without_new_profile_cannot_diagnose_from_old_capture(self, _which):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            old = root / "mismatch_cv/prof/op_summary.csv"
            old.parent.mkdir(parents=True)
            old.write_text(
                "Op Name,Task Duration(us),Task Start Time(us),Stream ID\nadd,10,0,0\n",
                encoding="utf-8",
            )
            rec = GlobalRecommendation(
                "cv",
                "cv",
                False,
                1.3,
                "high",
                top_candidates=["cv"],
                ranked_configs=[{"config": "cv", "weighted_predicted_speedup": 1.3}],
            )
            rows = {
                mode: {"median_us": 100, "valid_trials": 1}
                for mode in ["default", "cv"]
            }
            with patch.object(verifier, "_run_autotune_batch", return_value=(rows, {})):
                report = verifier.run_board_verification(
                    f'"{sys.executable}" -c pass',
                    rec,
                    root,
                    autotune_script=Path(__file__),
                    diagnose_mismatch=True,
                    baseline_profiling=parse_profiling_csv(old),
                )
            self.assertTrue(report.verified)
            self.assertTrue(old.is_file())
            self.assertEqual(report.mismatch_diagnoses, [])
            self.assertTrue(any("cv" in warning for warning in report.warnings))
