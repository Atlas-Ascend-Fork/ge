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

root=$(cd -- "$(dirname -- "$0")/../.." && pwd)
tmp=$(mktemp -d)
trap 'rm -rf -- "$tmp"' EXIT
cd "$tmp"

mkdir ge
cp "$root/build.sh" ge/
export ASCEND_HOME_PATH="$tmp"
cat >ge/CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(component NONE)
add_custom_target(${CANN_PACKAGES}
  COMMAND ${CMAKE_COMMAND} -E echo "${CANN_PACKAGES}" >> "${CMAKE_SOURCE_DIR}/built")
set(CPACK_GENERATOR TGZ)
include(CPack)
CMAKE

mkdir -p cmake/toolchain
for file in native.cmake "$tmp/host toolchain.cmake"; do
  echo 'file(WRITE "${CMAKE_BINARY_DIR}/selected" "ok")' >"cmake/toolchain/native.cmake"
  cp cmake/toolchain/native.cmake "$tmp/host toolchain.cmake"
  rm -rf ge/build
  bash ge/build.sh --ge_compiler --pkg-type=deb --extra-cmake-args="CMAKE_TOOLCHAIN_FILE=$file" >/dev/null 2>&1
  test -s ge/build/ge-compiler/selected
  echo "loaded $(basename "$file")"
done
