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

mkdir -p ge/scripts/test
cp "$root"/scripts/support_multiple_versions_of_lcov.sh ge/scripts/
cp "$root"/scripts/test/run_autofuse_test.sh ge/scripts/test/
cat >ge/CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(rebuild NONE)
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/graph_metadef")
add_custom_target(autofuse COMMAND ${CMAKE_COMMAND} -E touch built)
add_custom_target(test_common)
add_custom_target(autofusion_ut)
CMAKE
mkdir -p ge/output
for binary in test_common autofusion_ut; do
  printf '#!/bin/bash\ntouch "%s/ran"\n' "$tmp" > "ge/output/$binary"
  chmod +x "ge/output/$binary"
done
driver() {
  env -i PATH="$PATH" HOME="$HOME" bash ge/scripts/test/run_autofuse_test.sh "$@" >log 2>&1
}
driver
test -f ge/build/built
status=0
for module in common autofuse; do
  rm -f ran
  if driver -u -m "$module" || test -f ran; then
    echo "reused $module test"
    status=1
  fi
done
rm ge/build/built
# Fail configuration before the existing Makefile can be replaced.
mkdir -p bin
printf '#!/bin/bash\nexit 1\n' >bin/cmake
chmod +x bin/cmake
if PATH="$tmp/bin:$PATH" driver || test -e ge/build/built; then
  echo 'reused old Makefile'
  status=1
fi
echo "stale artifact checks: $status"
exit "$status"
