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

# Feed each production remove command a small trace without building the executor.
for kind in ut st; do
    dir="cov_executor_c_$kind"
    export BUILD_RELATIVE_PATH="build_$kind"
    export LCOV_IGNORE_ERRORS=""
    mkdir "$dir"
    for file in "src/executor.cc" "$BUILD_RELATIVE_PATH/opensrc/helper.cc"; do
        printf 'TN:\nSF:%s/%s\nDA:1,1\nend_of_record\n' "$work" "$file"
    done > "$dir/tmp.info"
    filter=$(grep -F "lcov -r $dir/tmp.info " "$root/scripts/build_executor_c.sh")
    bash -e -c "$filter"
    test "$(grep '^SF:' "$dir/coverage.info")" = "SF:$work/src/executor.cc"
done
