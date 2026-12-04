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

# 在线编译入口：构建自定义算子交付件并加载 OPP，用 GE Session 在线编译和执行
# 与入门样例（getting_started_add）相同契约的图（双输入、单节点 AddCustom，[8192] FP32 ND），同图两组数据自检。
# 图编译阶段触发 AddCustom::Compile（RTC 生成并保存非空 binary），
# RunGraph 阶段触发 AddCustom::Execute（按同一 key 选用该 binary）。
# 离线 OM 交付入口仍为 bash run.sh。

set -euo pipefail

if [[ $# -eq 1 && ( "$1" == "-h" || "$1" == "--help" ) ]]; then
  echo "Usage: bash run_online.sh (optional environment: DEVICE_ID)"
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
# 在线入口使用独立的 build_online/：与离线 run.sh 的 build/ 缓存完全隔离，
# 避免本脚本的 OFF 选项污染离线目标（反之亦然），两脚本可以任意顺序执行。
build_dir="${sample_dir}/build_online"
opp_root="${sample_dir}/output"
log_file="${build_dir}/online_session.log"

echo "[INFO] Configure and build the custom op delivery package and the online Session driver"
cmake -S "${sample_dir}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release \
  -DCOMPILABLE_ADD_BUILD_CUSTOM_OP=ON \
  -DCOMPILABLE_ADD_BUILD_SESSION_RUN=ON \
  -DCOMPILABLE_ADD_BUILD_GRAPH_BUILD=OFF \
  -DCOMPILABLE_ADD_BUILD_MODEL_EXEC=OFF || exit 1
cmake --build "${build_dir}" --parallel || exit 1
cmake --install "${build_dir}" || exit 1

export ASCEND_CUSTOM_OPP_PATH="${opp_root}${ASCEND_CUSTOM_OPP_PATH:+:${ASCEND_CUSTOM_OPP_PATH}}"
echo "[INFO] Load the delivery package and run online Session self-checks (two same-graph runs)"
mkdir -p "${build_dir}"
"${build_dir}/compilable_add_session_run" 2>&1 | tee "${log_file}"

# 核对 RTC 产物非空，且 Execute 加载了同样大小的 binary 并成功下发。
grep -Fq "aclrtcCompileProg succeeded" "${log_file}" || {
  echo "[ERROR] Compile evidence missing: RTC compilation did not run" >&2; exit 1; }
binary_size="$(awk '/binary data size: [1-9][0-9]*$/ {print $NF; exit}' "${log_file}")"
if [[ -z "${binary_size}" ]]; then
  echo "[ERROR] Compile evidence missing: kernel binary is empty" >&2; exit 1
fi
grep -Eq "binary loaded successfully, size: ${binary_size}$" "${log_file}" || {
  echo "[ERROR] Execute evidence missing: compiled binary was not loaded" >&2; exit 1; }
grep -Fq "kernel launched successfully with block_num: 8" "${log_file}" || {
  echo "[ERROR] Execute evidence missing: kernel was not launched" >&2; exit 1; }
grep -Fq "PASS: 2 cases (first run, second run)" "${log_file}" || {
  echo "[ERROR] Self-check evidence missing: the two same-graph runs did not both pass" >&2; exit 1; }

echo "[INFO] Online compile sample PASS: Compile produced the [8192] binary and Execute consumed it"
