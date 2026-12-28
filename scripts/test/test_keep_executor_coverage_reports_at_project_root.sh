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

mkdir -p ge/scripts bin
cp "$root"/scripts/{build_executor_c,support_multiple_versions_of_lcov}.sh ge/scripts/
cat >ge/CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(coverage NONE)
add_custom_target(select_targets)
set(test_dir "${CMAKE_BINARY_DIR}/tests/test_c/ut/testcase")
file(MAKE_DIRECTORY "${test_dir}/executor" "${test_dir}/acl")
foreach(test ut_ge_executor_c_utest ut_ge_executor_c_liteos_utest ut_dbg_liteos_static_utest)
  configure_file(/bin/true "${test_dir}/executor/${test}" COPYONLY)
endforeach()
configure_file(/bin/true "${test_dir}/acl/ut_ascendcl_c_utest" COPYONLY)
install(FILES CMakeLists.txt DESTINATION lib)
CMAKE
# Exercise the driver's output paths without instrumenting a device library.
cat >bin/lcov <<'LCOV'
#!/bin/bash
if [[ "$1" == --version ]]; then echo "lcov version 2.1"; exit 0; fi
if [[ "$1" == -r && ! -f "$2" ]]; then exit 1; fi
while (( $# )); do
  if [[ "$1" == -o ]]; then touch "$2"; exit $?; fi
  shift
done
exit 1
LCOV
cat >bin/genhtml <<'GENHTML'
#!/bin/bash
test -f "$1" && touch index.html
GENHTML
chmod +x bin/*
export PATH="$tmp/bin:$PATH"
check_report() {
  test -f "$1/coverage.info"
  # Older drivers also render HTML after collecting the trace.
  if grep -Eq '(^|[[:space:]])genhtml[[:space:]]+coverage[.]info' ge/scripts/build_executor_c.sh; then
    test -f "$1/index.html"
  fi
}
for options in -uc -sc -usc -suc; do
  rm -rf ge/cov_executor_c_{ut,st}
  bash ge/scripts/build_executor_c.sh "$options" >driver.log 2>&1 || { tail -2 driver.log; exit 1; }
  if [[ "$options" == *u* ]]; then check_report ge/cov_executor_c_ut; fi
  if [[ "$options" == *s* ]]; then check_report ge/cov_executor_c_st; fi
  echo "$options OK"
done
