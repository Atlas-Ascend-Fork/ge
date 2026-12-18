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
from argparse import Namespace
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import ge_ms_autotune as driver  # noqa: E402


class CommandTemplateTest(unittest.TestCase):
    def test_compile_preserves_json_argument(self):
        with tempfile.TemporaryDirectory() as tmp:
            args = Namespace(
                om_dir=Path(tmp),
                timeout=10,
                compile_argv=[
                    sys.executable,
                    "-c",
                    "import pathlib,sys; pathlib.Path(sys.argv[1]+'.om').write_text(sys.argv[2])",
                    "{om_prefix}",
                    '{"batch":4}',
                ],
            )
            paths = driver.compile_candidates(["default"], args)
            self.assertEqual(paths["default"].read_text(), '{"batch":4}')

    def test_target_preserves_shell_parameter_expansion(self):
        target = Namespace(
            cann_env=None, run_command="run --device ${DEVICE_ID:-0} --model {om}"
        )
        script = driver.remote_script(target, "/tmp/model.om", "/tmp/plog")
        self.assertEqual(
            script.splitlines()[-1],
            "run --device ${DEVICE_ID:-0} --model /tmp/model.om",
        )
