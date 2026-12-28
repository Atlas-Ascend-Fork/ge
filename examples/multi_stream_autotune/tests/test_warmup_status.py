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
import unittest
from argparse import Namespace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ge_ms_autotune as driver  # noqa: E402


class WarmupStatusTest(unittest.TestCase):
    def test_warmup_is_excluded_from_costs_but_not_error_checks(self):
        args = Namespace(drop_first=1, min_steps=5, main_graph=None)
        for ret, sync_ret in [(0, 0), (1, 0), (0, 1)]:
            with self.subTest(ret=ret, sync_ret=sync_ret):
                records = []
                for step in range(6):
                    cost = 80 if step == 0 else 10
                    record, error = driver.parse_step_line(
                        f"[GE_MS_TUNE][STEP] api=NnExecute mode=default model_id=7 step={step} "
                        f"start_us={step * 100} end_us={step * 100 + cost} cost_us={cost} "
                        f"sync_us=0 ret={ret if not step else 0} sync_ret={sync_ret if not step else 0}"
                    )
                    self.assertIsNone(error)
                    records.append(record)
                trial = driver.evaluate_trial("default", 1, 0, 1.0, records, [], args)
                self.assertEqual(trial.costs, [10] * 5)
                self.assertEqual(trial.valid, not (ret or sync_ret))
                self.assertEqual(
                    driver.summarize("default", [trial]).valid_trials, int(trial.valid)
                )
