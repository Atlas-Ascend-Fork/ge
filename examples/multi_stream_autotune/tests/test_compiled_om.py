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


class CompiledOmTest(unittest.TestCase):
    def test_reused_directory_requires_new_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            old = root / "model_default.om"
            old.write_bytes(b"previous")
            args = Namespace(
                om_dir=root,
                timeout=10,
                compile_argv=[sys.executable, "-c", "pass", "{om_prefix}"],
            )
            with self.assertRaises(driver.AutotuneError):
                driver.compile_candidates(["default"], args)
            self.assertEqual(old.read_bytes(), b"previous")

    def test_fresh_dynamic_output_alongside_recent_static_model(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "model_default.om").write_bytes(b"previous")
            args = Namespace(
                om_dir=root,
                timeout=10,
                compile_argv=[
                    sys.executable,
                    "-c",
                    "import pathlib,sys; pathlib.Path(sys.argv[1]+'_linux_aarch64.om').write_bytes(b'new')",
                    "{om_prefix}",
                ],
            )
            paths = driver.compile_candidates(["default"], args)
            self.assertEqual(paths["default"].read_bytes(), b"new")
