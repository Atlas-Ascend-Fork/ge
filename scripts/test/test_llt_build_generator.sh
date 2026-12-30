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
cp "$root/scripts/build_fwk.sh" scripts/
cat > CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(llt_probe NONE)
add_custom_target(select_targets COMMAND "${CMAKE_COMMAND}" -E touch selected)
CMAKE

run_build() {
  rm -rf build
  env -i PATH="$PATH" HOME="$HOME" ONLY_BUILD=1 CMAKE_GENERATOR="$generator" \
    bash "$@" -j2 > build.log 2>&1
  test -f build/selected
}

for generator in "Unix Makefiles" Ninja; do
  if [[ "$generator" == Ninja ]] && ! command -v ninja >/dev/null; then
    echo "Skipping Ninja because it is unavailable"
    continue
  fi
  run_build scripts/build.sh -n -o
  run_build scripts/build_fwk.sh -v
done
