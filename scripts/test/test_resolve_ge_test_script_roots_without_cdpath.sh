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
cp "$root"/scripts/{build,build_fwk,build_executor_c,support_multiple_versions_of_lcov}.sh ge/scripts/
cp "$root/scripts/test/run_autofuse_test.sh" ge/scripts/test/
for script in ge/scripts/build{,_fwk,_executor_c}.sh ge/scripts/test/run_autofuse_test.sh; do
  CDPATH=. bash "$script" -h >help
  grep -qi usage help
  echo "$script OK"
done
