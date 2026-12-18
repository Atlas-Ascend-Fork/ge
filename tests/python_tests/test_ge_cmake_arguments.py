# ----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------------------------------------

import subprocess
import unittest
from pathlib import Path


class CMakeArgumentTest(unittest.TestCase):
    def test_extra_arguments_are_parsed_in_full(self):
        script = Path(__file__).resolve().parents[2] / "build.sh"
        for separator in (",", ",\n", ",\r\n", "\r"):
            with self.subTest(separator=separator):
                value = f"USE_CXX11_ABI=0{separator}ENABLE_MOD_EXT=ON"
                result = subprocess.run(
                    ["bash", str(script), "--extra-cmake-args=" + value, "--help"],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                if separator == ",":
                    self.assertEqual(result.returncode, 0)
                    self.assertIn("Set ENABLE_MOD_EXT to ON", result.stdout)
                else:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("--extra-cmake-args", result.stderr)
