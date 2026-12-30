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
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
mkdir -p "$work/scripts" "$work/bin"
cp "$root/scripts/build.sh" "$root/scripts/support_multiple_versions_of_lcov.sh" "$work/scripts/"
cd "$work"
cat > CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(air_package_test NONE)
add_custom_target(select_targets)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/rts.txt" "${ENABLE_RTS_LLT}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/fe.ini" "build marker")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/fe.ini" DESTINATION lib)
CMAKE
printf '#!/bin/sh\necho "lcov 1.16"\n' > bin/lcov
chmod +x bin/lcov

build() {
  env -i PATH="$work/bin:$PATH" HOME="$HOME" bash scripts/build.sh "$@" > build.log 2>&1 || {
    tail -20 build.log
    return 1
  }
}

build -j2
test -f output/lib/fe.ini
echo "Default RTS setting: $(cat build/rts.txt)"
test -f output/air.tar || { echo 'Missing output/air.tar after install'; exit 1; }
test "$(tar -xOzf output/air.tar compiler/lib64/plugin/opskernel/fe_config/fe.ini)" = 'build marker'
echo 'AIR package contains installed fe.ini'
rm output/air.tar
build -r -u -o
test "$(cat build/rts.txt)" = on
test ! -e output/air.tar
echo 'RTS compile-only build skips packaging'
