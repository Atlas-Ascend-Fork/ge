#!/usr/bin/env bash
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

set -euo pipefail

if [[ $# -eq 1 && ( "$1" == "-h" || "$1" == "--help" ) ]]; then
  echo "Usage: bash run.sh (optional environment: ASCENDC_NPU_ARCH, DEVICE_ID)"
  exit 0
fi
if [[ $# -ne 0 ]]; then
  echo "[ERROR] Unexpected arguments. Use --help for usage." >&2
  exit 1
fi
if [[ "$(uname -s)" != "Linux" ]]; then
  echo "[ERROR] This sample requires Linux and a CANN/NPU environment." >&2
  exit 2
fi
if [[ -z "${ASCEND_HOME_PATH:-}" || ! -d "${ASCEND_HOME_PATH}/include" ]]; then
  echo "[ERROR] Source the CANN Toolkit set_env.sh before running this sample." >&2
  exit 2
fi
if ! command -v cmake >/dev/null 2>&1; then
  echo "[ERROR] CMake is required." >&2
  exit 2
fi

sample_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${sample_dir}/build"
opp_root="${sample_dir}/output"

echo "[INFO] Configure, build and install the Add delivery package"
cmake -S "${sample_dir}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release \
  "-DASCENDC_NPU_ARCH=${ASCENDC_NPU_ARCH:-dav-2201}" || exit 1
cmake --build "${build_dir}" --parallel || exit 1
cmake --install "${build_dir}" --prefix "${opp_root}" || exit 1

export ASCEND_CUSTOM_OPP_PATH="${opp_root}${ASCEND_CUSTOM_OPP_PATH:+:${ASCEND_CUSTOM_OPP_PATH}}"
echo "[INFO] Load the delivery package and run Session self-checks"
"${build_dir}/getting_started_add_session_run" || exit 1
