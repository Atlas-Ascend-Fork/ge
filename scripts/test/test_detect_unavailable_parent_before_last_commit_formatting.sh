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

mkdir -p src/scripts src/inc
cp "$root"/scripts/{check_clang_format,format_source_code}.sh src/scripts/
git init -q src
git -C src -c user.name=Test -c user.email=test@example.invalid commit -qm initial --allow-empty
echo 'int    x;' >src/inc/a.h
git -C src add inc
git -C src -c user.name=Test -c user.email=test@example.invalid commit -qm change
git clone -q --depth=1 "file://$tmp/src" shallow
for script in check_clang_format format_source_code; do
  if bash src/scripts/"$script.sh" -l >result 2>&1 && [[ "$script" == check_clang_format ]]; then exit 1; fi
  mkdir -p shallow/scripts
  cp src/scripts/"$script.sh" shallow/scripts/
  if bash shallow/scripts/"$script.sh" -l >result 2>&1; then cat result; exit 1; fi
  grep 'without its parent' result
done
grep -Fx 'int x;' src/inc/a.h
bash src/scripts/check_clang_format.sh -l
