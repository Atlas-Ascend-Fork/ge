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

import csv
import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


class SummaryExportTest(unittest.TestCase):
    def test_constant_steps_have_zero_cv_in_both_reports(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            app = root / "emit_steps.py"
            app.write_text(
                "for i in range(6):\n"
                "    print(f'[GE_MS_TUNE][STEP] api=NnExecute mode=default model_id=7 '"
                "f'step={i} start_us={i*100} end_us={i*100+40} cost_us=40 '"
                "'sync_us=0 ret=0 sync_ret=0')\n",
                encoding="utf-8",
            )
            driver = Path(__file__).resolve().parents[1] / "ge_ms_autotune.py"
            subprocess.run(
                [
                    sys.executable,
                    str(driver),
                    "--run-command",
                    f'"{sys.executable}" "{app}"',
                    "--configs",
                    "default",
                    "--repeat",
                    "1",
                    "--output-dir",
                    str(root),
                ],
                check=True,
            )
            summary = next(root.glob("run_*/summary.json"))
            data = json.loads(summary.read_text(encoding="utf-8"))
            self.assertEqual(data["summaries"][0]["cv"], 0.0)
            with summary.with_suffix(".csv").open(encoding="utf-8", newline="") as src:
                row = next(csv.DictReader(src))
            self.assertEqual(float(row["cv"]), 0.0)
