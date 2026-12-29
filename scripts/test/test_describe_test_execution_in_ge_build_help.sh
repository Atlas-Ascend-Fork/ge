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

# Confirm the execution defaults before checking the corresponding help text.
(
  set +u
  source <(sed -n '/^checkopts()/,/^}/p' "$root/scripts/build.sh")
  OPTIND=1
  checkopts -n -u
  test "$ENABLE_UT/$ENABLE_RUN_LLT" = on/on
  echo "AIR -n -u runs tests"
  OPTIND=1
  checkopts -n -u -o
  test "$ENABLE_UT/$ENABLE_RUN_LLT" = on/off
  echo "AIR -n -u -o skips execution"
)
(
  set +u
  source <(sed -n '/^checkopts()/,/^}/p' "$root/scripts/build_fwk.sh")
  OPTIND=1
  checkopts -u
  test "$ENABLE_GE_UT/$ENABLE_RT2_UT" = on/on
  echo "Framework -u selects GE and RT2"
)
bash "$root/scripts/build.sh" -h >air.help
bash "$root/scripts/build_fwk.sh" -h >fwk.help
grep -E '^ +-o ' air.help
grep -E '^ +-u ' fwk.help
grep -Eq '^ +-o .*without running.*run by default' air.help
grep -Eq '^ +-u .*run GE and RT2.*ONLY_BUILD=1' fwk.help
