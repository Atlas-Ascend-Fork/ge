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

from ge_ms_advisor.analysis.no_benefit_analyzer import diagnose_post_verify_mismatch
from ge_ms_advisor.parsers.profiling_parser import parse_profiling_csv


class StreamEvidenceTest(unittest.TestCase):
    def test_only_steady_model_streams_support_split_diagnosis(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "op_summary.csv"
            for stream, expected in [
                ("", "UNKNOWN_NO_STREAM_ID"),
                ("0", "NO_STREAM_SPLIT"),
            ]:
                with self.subTest(stream=stream):
                    path.write_text(
                        "Model ID,Step ID,Stream ID,Op Name,Task Start Time(us),Task Duration(us)\n"
                        "4294967295,0,42,init,0,5\n"
                        "1,1,7,add,100,10\n"
                        f"1,2,{stream},add,200,10\n",
                        encoding="utf-8",
                    )
                    data = parse_profiling_csv(path)
                    diagnosis = diagnose_post_verify_mismatch("cv", data, data)
                    self.assertEqual(diagnosis.parallel_status, expected)
