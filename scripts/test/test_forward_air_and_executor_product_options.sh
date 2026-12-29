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

mkdir -p ge/scripts
cp "$root"/scripts/{build,build_executor_c,support_multiple_versions_of_lcov}.sh ge/scripts/
cat >ge/CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(options NONE)
file(WRITE "${CMAKE_BINARY_DIR}/selected" "${PLATFORM} ${PRODUCT}\n")
message(FATAL_ERROR "End of configure probe")
CMAKE
for script in ge/scripts/{build,build_executor_c}.sh; do
  for form in split joined; do
    rm -rf ge/build
    if [[ "$form" == split ]]; then
      args=(-g ascend031 -p train)
    else
      args=(-gascend031 -ptrain)
    fi
    env -i PATH="$PATH" HOME="$HOME" bash "$script" "${args[@]}" >log 2>&1 || true
    grep -Fx 'train ascend031' ge/build/selected
  done
  rm -rf ge/build
  if bash "$script" -g >log 2>&1; then exit 1; fi
  test ! -e ge/build/selected
done
