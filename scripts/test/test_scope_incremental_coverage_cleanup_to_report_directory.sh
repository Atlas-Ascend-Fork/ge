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
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cd "$tmp"

# Exercise the report directory lifecycle without depending on addlcov.
for script in build_fwk build_executor_c; do
  (
    BASEPATH="$tmp/$script"
    mkdir -p "$BASEPATH/diff" "$BASEPATH/cov/diff"
    cd "$BASEPATH"
    touch diff/keep cov/diff/stale
    mk_dir() { mkdir -p "$1"; }
    git() { echo "sample change"; }
    addlcov() { touch "$5"; }
    get_genhtml_ignore_errors() { :; }
    genhtml() { :; }
    source <(sed -n '/^generate_inc_coverage()/,/^}/p' "$root/scripts/$script.sh")
    generate_inc_coverage
    test -f diff/keep
    test ! -e cov/diff/stale
    test -s cov/diff/inc_change_diff.txt
    test -f cov/diff/inc_coverage.info
    echo "$script OK"
  )
done
