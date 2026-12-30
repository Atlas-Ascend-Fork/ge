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
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


CHECK = Path(__file__).resolve().parents[2] / ".gitcode/scripts/om2_doc_check.py"


class Om2CoverageTest(unittest.TestCase):
    def test_macro_locations(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            header = root / "inc/framework/om2/model_api/om2_model_api.h"
            header.parent.mkdir(parents=True)
            command = [sys.executable, str(CHECK), "--repo-root", str(root)]
            header.write_text(
                "#define DECL(T) struct T { int data; };\n"
                "DECL(Header)\n"
                "struct End { int size; };\n",
                encoding="utf-8",
            )
            output = root / "symbols.json"
            subprocess.run(
                [*command, "--dump-symbols", "--dump-output", str(output)], check=True
            )
            symbols = json.loads(output.read_text(encoding="utf-8"))
            self.assertEqual(symbols["structs"], {"Header": ["data"], "End": ["size"]})


if __name__ == "__main__":
    unittest.main()
