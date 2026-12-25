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

# Run only the compiler checks with controlled GCC version output.
check="$root/scripts/check_env.sh"
sed -n '/^REQUIRED_GCC_MIN=/p; /^log_pass()/,/^print_header()/ { /^print_header()/!p; }' "$check" >probe.sh
sed -n '/^if check_command gcc; then/,/^# .*3\. Python3/ { p; /^# .*3\. Python3/q; }' "$check" >>probe.sh
gcc() {
  case "$1" in
    -dumpfullversion) [[ "$full" != 4.8.5 ]] || return 1; echo "$full" ;;
    -dumpversion) if [[ "$full" == 4.8.5 ]]; then echo "$full"; else echo 7; fi ;;
    *) return 1 ;;
  esac
}
g++() { gcc "$@"; }
failed=0
for full in 7.2.0 7.3.0 7.5.0 4.8.5; do
  PASS_COUNT=0 WARNING_COUNT=0 ERROR_COUNT=0 GREEN= RED= NC= BLUE= YELLOW= DISTRO= PKG_MGR=
  source ./probe.sh >/dev/null
  echo "$full => $GCC_VER $GPP_VER errors=$ERROR_COUNT"
  test "$GCC_VER" = "$full" || failed=1
  if [[ "$full" == 7.2.0 || "$full" == 4.8.5 ]]; then
    test "$ERROR_COUNT" -ge 1 || failed=1
  else
    test "$ERROR_COUNT" = 0 || failed=1
  fi
  test "$GPP_VER" = "$full" || failed=1
done
exit "$failed"
