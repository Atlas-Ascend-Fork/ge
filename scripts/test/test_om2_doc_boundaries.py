#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CHECK = Path(__file__).resolve().parents[2] / ".gitcode/scripts/om2_doc_check.py"


class Om2CoverageTest(unittest.TestCase):
    def test_doc_boundaries(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            header = root / "inc/framework/om2/model_api/om2_model_api.h"
            header.parent.mkdir(parents=True)
            command = [sys.executable, str(CHECK), "--repo-root", str(root)]
            header.write_text(
                "struct Header { int length; }; enum class Kind { FIRST };\n",
                encoding="utf-8",
            )
            doc = root / "doc.md"
            for text, expected in (
                ("读取Header字段length并检查Kind枚举的FIRST项", 0),
                ("Header length Kind FIRST", 0),
                ("Header length_bytes Kind FIRST", 1),
                ("MyHeader length Kind FIRST", 1),
                ("Header length Kind FIRST2", 1),
            ):
                with self.subTest(text=text):
                    doc.write_text(text, encoding="utf-8")
                    result = subprocess.run(
                        [*command, "--doc-path", str(doc)], check=False
                    )
                    self.assertEqual(result.returncode, expected)


if __name__ == "__main__":
    unittest.main()
