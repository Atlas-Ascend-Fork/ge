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
# Triton Add 的 GE Session 原生入口：不依赖 TensorFlow，直接验证 add_kernel.npubin 能由 GE 交付件独立下发。
#   1. 定位 npubin：优先 TRITON_ADD_NPUBIN 环境变量；否则在 TRITON_CACHE_DIR（默认 ~/.triton/cache）下搜 add_kernel.npubin，
#      恰好一个时选用，没有或多个（混用缓存）时退出并要求显式指定，避免任取的 npubin 与当前环境的 FFTS 探测错配；
#   2. 判定 FFTS：未设置 TRITON_ADD_FFTS_ADDR 时用 probe_ffts.py 探测，探测失败时打印其输出并退出，不默认为 False；
#   3. 构建 libcust_opapi.so（按标准 OPP 布局输出）和 Session 驱动；
#   4. 把 output/ 加入 ASCEND_CUSTOM_OPP_PATH，用 GE Session 构图执行两组数据，逐元素校验 8192 个输出。
# 退出码：0 全部通过，1 定位/探测/构建/执行/校验失败，2 前置环境缺失。

set -euo pipefail

if [[ $# -eq 1 && ( "$1" == "-h" || "$1" == "--help" ) ]]; then
  echo "Usage: bash run_session.sh (optional environment: TRITON_ADD_NPUBIN, TRITON_CACHE_DIR, TRITON_ADD_FFTS_ADDR, DEVICE_ID)"
  echo "  TRITON_ADD_NPUBIN: path of add_kernel.npubin. When unset, TRITON_CACHE_DIR is searched and exactly one match is required."
  echo "  TRITON_ADD_FFTS_ADDR: '1' (default) passes ffts_addr as the first kernel arg; '0' omits it."
  echo "  When unset, the script probes the npubin's FFTS setting (README step 0) and sets it automatically."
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
for command_name in cmake g++; do
  if ! command -v "${command_name}" >/dev/null 2>&1; then
    echo "[ERROR] required command not found: ${command_name}" >&2
    exit 2
  fi
done

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${script_dir}/build"
install_dir="${script_dir}/output"
log_file="${build_dir}/session_run.log"

# 1. 定位 Triton 编译产物 npubin。
npubin="${TRITON_ADD_NPUBIN:-}"
if [[ -z "${npubin}" ]]; then
  cache_dir="${TRITON_CACHE_DIR:-$HOME/.triton/cache}"
  if [[ ! -d "${cache_dir}" ]]; then
    echo "[ERROR] Triton cache directory not found: ${cache_dir}. Run add_custom_kernel/add_custom_kernel.py first, or set TRITON_ADD_NPUBIN." >&2
    exit 1
  fi
  # 混用缓存里可能有多个同名 npubin（不同样例、设备或 Triton 版本），任取一个会与当前环境的 FFTS 探测错配，
  # 因此只在恰好一个时自动选用；多于一个时列出候选并要求显式指定。
  npubin_list="$(find "${cache_dir}" -type f -name 'add_kernel.npubin' 2>/dev/null | sort || true)"
  if [[ -z "${npubin_list}" ]]; then
    echo "[ERROR] add_kernel.npubin not found under ${cache_dir}. Run add_custom_kernel/add_custom_kernel.py first, or set TRITON_ADD_NPUBIN." >&2
    exit 1
  fi
  if [[ "${npubin_list}" == *$'\n'* ]]; then
    echo "[ERROR] multiple add_kernel.npubin found under ${cache_dir}, refusing to pick one arbitrarily:" >&2
    while IFS= read -r candidate; do echo "  ${candidate}" >&2; done <<< "${npubin_list}"
    echo "[ERROR] set TRITON_ADD_NPUBIN to the intended file, or regenerate it under a dedicated TRITON_CACHE_DIR (see README)." >&2
    exit 1
  fi
  npubin="${npubin_list}"
fi
if [[ ! -s "${npubin}" ]]; then
  echo "[ERROR] npubin is missing or empty: ${npubin}" >&2
  exit 1
fi
echo "[INFO] npubin: ${npubin} ($(stat -c %s "${npubin}" 2>/dev/null || stat -f %z "${npubin}") bytes)"

# 1b. 判定 npubin 是否启用 FFTS 调度（README 步骤 0），决定 kernel args 首参是否为 ffts_addr。
#     用户已显式设置 TRITON_ADD_FFTS_ADDR 时跳过探测。判定逻辑与 triton-ascend 生成 launcher 时一致，
#     必须在生成 npubin 的同一环境中运行；探测失败时打印其输出并退出，不能当作 False 处理。
if [[ -z "${TRITON_ADD_FFTS_ADDR:-}" ]]; then
  # 探测不能直接写进 $(...)：set -e + pipefail 会在探测脚本失败时静默退出，吞掉下面的提示和探测脚本自己的 stderr。
  set +e
  ffts_probe_log="$(python3 "${script_dir}/probe_ffts.py" 2>&1)"
  ffts_probe_status=$?
  set -e
  ffts_probe="$(printf '%s\n' "${ffts_probe_log}" | tail -n 1)"
  if [[ "${ffts_probe_status}" -ne 0 || ( "${ffts_probe}" != "1" && "${ffts_probe}" != "0" ) ]]; then
    echo "[ERROR] cannot determine whether the npubin needs ffts_addr (probe exited with ${ffts_probe_status}):" >&2
    printf '%s\n' "${ffts_probe_log}" >&2
    echo "[ERROR] run this script in the environment that compiled the npubin (torch, torch_npu, Triton-Ascend importable, NPU visible), or set TRITON_ADD_FFTS_ADDR=1|0 explicitly (README step 0)." >&2
    exit 1
  fi
  export TRITON_ADD_FFTS_ADDR="${ffts_probe}"
  echo "[INFO] FFTS probe: need ffts_addr = $([[ "${ffts_probe}" == "1" ]] && echo True || echo False) -> TRITON_ADD_FFTS_ADDR=${TRITON_ADD_FFTS_ADDR}"
else
  echo "[INFO] TRITON_ADD_FFTS_ADDR=${TRITON_ADD_FFTS_ADDR} (set by user)"
fi

echo "[INFO] Configure and build the GE deliverable and the Session runner"
cmake -S "${script_dir}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release
cmake --build "${build_dir}" -j"$(nproc 2>/dev/null || echo 8)"
cmake --install "${build_dir}" > /dev/null

opp_lib="$(find "${install_dir}/op_graph/lib" -name libcust_opapi.so -print -quit 2>/dev/null || true)"
runner="${install_dir}/triton_add_session_run"
if [[ -z "${opp_lib}" || ! -x "${runner}" ]]; then
  echo "[ERROR] deliverable or Session runner was not installed under ${install_dir}" >&2
  exit 1
fi

# GE 从标准 OPP 包布局加载算子实现库。
export ASCEND_CUSTOM_OPP_PATH="${install_dir}${ASCEND_CUSTOM_OPP_PATH:+:${ASCEND_CUSTOM_OPP_PATH}}"
export TRITON_ADD_NPUBIN="${npubin}"

echo "[INFO] Run the Triton Add graph on GE Session (two runs, 8192 elements each)"
set +e
"${runner}" 2>&1 | tee "${log_file}"
run_status=${PIPESTATUS[0]}
set -e
if [[ "${run_status}" -ne 0 ]]; then
  echo "[ERROR] Session runner exited with status ${run_status}" >&2
  exit 1
fi

# 机制观察（信息性，不作失败判定）：execute 回调次数取决于 GE 执行路径（V1 静态下沉只录制一次，
# 动态路径每次 RunGraph 都进入回调），属实现细节。正确性由数值逐元素校验与 args 布局校验保证；
# 两组数据的校验由 Session 驱动各做一次（checked all 8192 ×2），与下发次数无关。
launch_count="$(grep -Fc "TRITON_ADD_EXECUTE_LAUNCHED=1" "${log_file}" || true)"
echo "[INFO] kernel execute callback marker count: ${launch_count} (reference only; depends on GE execution path)"
if [[ "$(grep -Fc "checked all 8192 output elements" "${log_file}" || true)" -ne 2 ]]; then
  echo "[ERROR] expected 2 full-output checks (first+second run)" >&2
  exit 1
fi
if ! grep -Fq "TRITON_ADD_EXECUTE_LAUNCHED=1" "${log_file}" || ! grep -Fq "npubin=${npubin}" "${log_file}"; then
  echo "[ERROR] kernel launch marker does not reference the located npubin: ${npubin}" >&2
  exit 1
fi
if ! grep -Fq "PASS: 2 cases (first run, second run)" "${log_file}"; then
  echo "[ERROR] Session runner did not report PASS" >&2
  exit 1
fi
if ! grep -Fq "TRITON_ADD_ARGS_LAYOUT ffts_addr=${TRITON_ADD_FFTS_ADDR} " "${log_file}"; then
  echo "[ERROR] kernel args layout does not match TRITON_ADD_FFTS_ADDR=${TRITON_ADD_FFTS_ADDR}" >&2
  exit 1
fi

echo "[INFO] Triton Add GE Session sample PASS (npubin launched by GE deliverable without TensorFlow, ffts_addr=${TRITON_ADD_FFTS_ADDR})"
