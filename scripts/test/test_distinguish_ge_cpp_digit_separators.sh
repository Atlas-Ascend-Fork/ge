#!/bin/bash
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
set -euo pipefail
root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cd "$tmp"
mkdir inc
cat >inc/check.h <<'HEADER'
int *decimal = new int[8];
int *sized = 1'000 > 0 ? new int : nullptr;
int *hex_value = 0xAB'CD > 0 ? new int : nullptr;
int *fraction = .1'25 > 0 ? new int : nullptr;
constexpr auto letter = u8'x'; int *after_char = new int;
constexpr char note[] = "1'000 new int";
constexpr auto mark = '\'';
HEADER
g++ -std=c++17 -x c++ -fsyntax-only inc/check.h
status=0
python3 "$root/.gitcode/scripts/api_spec_check.py" --repo-root "$tmp" --repo-name ge --all --json actual.json >check.log 2>&1 || status=$?
test "$status" = 1
python3 - <<'PYTHON'
import json
from pathlib import Path
hits = [item["line"] for item in json.loads(Path("actual.json").read_text())["findings"]
        if item["rule"] == "2.1-raw-new-delete"]
print("Raw allocation lines", hits)
assert hits == [1, 2, 3, 4, 5]
PYTHON
