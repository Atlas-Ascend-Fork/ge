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

if ! command -v ninja >/dev/null; then
  echo "Ninja unavailable, skipping"
  exit 0
fi
mkdir -p ge/scripts/test
cp "$root"/scripts/{build_executor_c,support_multiple_versions_of_lcov}.sh ge/scripts/
cp "$root/scripts/test/run_autofuse_test.sh" ge/scripts/test/
ar rcs ge/libge_executor.a
cat >ge/CMakeLists.txt <<'CMAKE'
cmake_minimum_required(VERSION 3.16)
project(generators C)
foreach(target select_targets autofuse)
  add_custom_target(${target} COMMAND ${CMAKE_COMMAND} -E touch ${target}.built)
endforeach()
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/graph_metadef")
if(ENABLE_GE_C_LLT)
  # The test-only target does not build the production install tree.
  install(FILES missing/libge_common.so DESTINATION lib)
  file(WRITE "${CMAKE_BINARY_DIR}/probe.c" "int main(void) { return 0; }\n")
  foreach(test ut_ge_executor_c_utest ut_ge_executor_c_liteos_utest ut_dbg_liteos_static_utest ut_ascendcl_c_utest)
    set(module executor)
    if(test STREQUAL "ut_ascendcl_c_utest")
      set(module acl)
    endif()
    add_executable(${test} "${CMAKE_BINARY_DIR}/probe.c")
    set_target_properties(${test} PROPERTIES RUNTIME_OUTPUT_DIRECTORY
      "${CMAKE_BINARY_DIR}/tests/test_c/ut/testcase/${module}")
    add_dependencies(select_targets ${test})
  endforeach()
else()
  install(FILES libge_executor.a DESTINATION lib/c)
endif()
CMAKE
status=0
for generator in "Unix Makefiles" Ninja; do
  for script in build_executor_c.sh test/run_autofuse_test.sh; do
    rm -rf ge/build ge/output
    if ! CMAKE_GENERATOR="$generator" bash ge/scripts/"$script" -v -j2 >build.log 2>&1; then
      echo "$generator $script failed"
      status=1
      continue
    fi
    if [[ "$script" == build_executor_c.sh ]]; then
      test -f ge/build/select_targets.built
      tar -tzf ge/output/ge_executor_lib.tar | grep -Fx runtime/lib/libge_executor.a
    else
      test -f ge/build/autofuse.built
    fi
    echo "$generator $script OK"
  done
  for mode in u s; do
    rm -rf ge/output ge/build_ut ge/build_st
    if ! CMAKE_GENERATOR="$generator" bash ge/scripts/build_executor_c.sh "-$mode" -j2 >build.log 2>&1; then
      tail -n 15 build.log
      status=1
      continue
    fi
    test "$(grep -c 'Begin to run tests WITH leaks check' build.log)" = 4
    echo "$generator executor C -$mode OK"
  done
done
exit "$status"
