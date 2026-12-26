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

import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from ge_ms_advisor.analysis.recommender import GlobalRecommendation
from ge_ms_advisor.verification import board_verifier as verifier


class EarlyStopThresholdTest(unittest.TestCase):
    def test_keep_searching_below_stop_or_winner_threshold(self):
        for minimum, stop, prediction, first in [
            (1.05, 1.20, 1.10, 110),
            (1.20, 1.10, 1.21, 118),
        ]:
            with self.subTest(minimum=minimum), tempfile.TemporaryDirectory() as tmp:
                rec = GlobalRecommendation(
                    "cv",
                    "cv",
                    False,
                    prediction,
                    "high",
                    min_speedup=minimum,
                    top_candidates=["cv", "MainStream:2"],
                    ranked_configs=[
                        {"config": mode, "weighted_predicted_speedup": prediction}
                        for mode in ["cv", "MainStream:2"]
                    ],
                )
                batches = [
                    (
                        {
                            "default": {"median_us": base, "valid_trials": 1},
                            mode: {"median_us": 100, "valid_trials": 1},
                        },
                        {},
                    )
                    for mode, base in [("cv", first), ("MainStream:2", 130)]
                ]
                with patch.object(verifier, "_run_autotune_batch", side_effect=batches):
                    report = verifier.run_board_verification(
                        "true",
                        rec,
                        Path(tmp),
                        autotune_script=Path(__file__),
                        early_stop_min_speedup=stop,
                    )
                self.assertFalse(report.early_stopped)
                self.assertEqual(report.winner_label, "MainStream:2")
