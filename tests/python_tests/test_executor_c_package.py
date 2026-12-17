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
import tarfile
import tempfile
import unittest
from pathlib import Path


class ExecutorPackageTest(unittest.TestCase):
    def test_archive_requires_installed_library(self):
        script = Path(__file__).resolve().parents[2] / "scripts/build_executor_c.sh"
        source = script.read_text(encoding="utf-8")
        package_start = source.index("generate_package()")
        package = source[package_start:].split("\n}", 1)[0]
        setup = """
set -e
BASEPATH="$PWD"
OUTPUT_PATH="$PWD/output"
mk_dir() { mkdir -p "$1"; }
"""
        for content in (None, b"", b"library"):
            with self.subTest(content=content), tempfile.TemporaryDirectory() as tmp:
                output = Path(tmp) / "output"
                library = output / "lib/c/libge_executor.a"
                library.parent.mkdir(parents=True)
                if content is not None:
                    library.write_bytes(content)
                result = subprocess.run(
                    ["bash", "-c", setup + package + "\n}\ngenerate_package"],
                    cwd=tmp,
                    capture_output=True,
                    check=False,
                )
                archive = output / "ge_executor_lib.tar"
                if content:
                    self.assertEqual(result.returncode, 0)
                    with tarfile.open(archive) as package_tar:
                        member = package_tar.extractfile("runtime/lib/libge_executor.a")
                        self.assertEqual(member.read(), content)
                else:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertFalse(archive.exists())
