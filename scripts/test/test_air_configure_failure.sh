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
trap 'rm -rf -- "$work"' EXIT
mkdir "$work/scripts"
cp "$root/scripts/support_multiple_versions_of_lcov.sh" "$work/scripts/"
cp "$root/scripts/build.sh" "$work/scripts/"
cd "$work"
cat > CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(air_probe NONE)
if(DEFINED ENV{AIR_PROBE_FAIL})
  message(FATAL_ERROR "probe configuration failed")
endif()
add_custom_target(select_targets COMMAND "${CMAKE_COMMAND}" -E touch selected)
CMAKE

run_air() {
  env -i PATH="$PATH" HOME="$HOME" CMAKE_GENERATOR="Unix Makefiles" "$@" \
    bash scripts/build.sh -n -o > build.log 2>&1
}

run_air
test -f build/selected
rm build/selected
if run_air AIR_PROBE_FAIL=1; then
  echo "AIR accepted a failed configure step" >&2
  exit 1
fi
grep -q "probe configuration failed" build.log
test ! -f build/selected
