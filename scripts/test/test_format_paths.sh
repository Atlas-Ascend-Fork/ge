#!/bin/bash
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/../.." && pwd)
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
cd "$work"
git init -q
git config core.quotePath true
mkdir -p scripts inc/nested
cp "$root"/scripts/{check_clang_format,format_source_code}.sh scripts/
echo 'BasedOnStyle: LLVM' > .clang-format
file="inc/nested/示例 file.h"
echo 'int value;' > "$file"
git add "$file"

for mode in -c -a; do
    echo 'int    value;' > "$file"
    if bash scripts/check_clang_format.sh "$mode"; then
        echo "Unformatted file went undetected in $mode" >&2
        exit 1
    fi
    bash scripts/format_source_code.sh "$mode"
    grep -Fx 'int value;' "$file"
    bash scripts/check_clang_format.sh "$mode"
done
