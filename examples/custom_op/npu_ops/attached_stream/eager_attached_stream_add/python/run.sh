#!/usr/bin/env bash
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
# Python 执行期辅流 Add 入口：构建 OPP 原型库、ES 构图 wrapper 和预编译 Add launcher，
# 用 GE Python Session 在线执行两次并逐元素校验。execute 回调申请框架托管的辅流，
# 用 pyACL event 做主辅流同步，把 kernel 下发到辅流。
# 退出码：0 全部通过，1 构建/执行/校验失败，2 前置环境缺失。

set -euo pipefail

if [[ $# -eq 1 && ( "$1" == "-h" || "$1" == "--help" ) ]]; then
  echo "Usage: bash run.sh (optional environment: DEVICE_ID, ASCENDC_NPU_ARCH)"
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
for command_name in cmake python3; do
  if ! command -v "${command_name}" >/dev/null 2>&1; then
    echo "[ERROR] required command not found: ${command_name}" >&2
    exit 2
  fi
done

sample_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${sample_dir}/build"
opp_root="${sample_dir}/output"
plugin_dir="${sample_dir}/src/ge"
es_lib_dir="${build_dir}/es_output/lib64"
es_generated_code_dir="${build_dir}/es_custom_build/generated_code"
es_python_package_dir="${build_dir}/python_package"
launcher_lib="${build_dir}/launcher/libpython_attached_stream_add_launcher.so"
log_file="${build_dir}/online_python.log"

echo "[INFO] Configure and build the OPP proto, ES wrapper and precompiled Add launcher"
cmake -S "${sample_dir}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release \
  "-DASCENDC_NPU_ARCH=${ASCENDC_NPU_ARCH:-dav-2201}"
cmake --build "${build_dir}" --target install_es_custom python_attached_stream_add_launcher --parallel

if ! find "${opp_root}/op_graph/lib" -name libcust_opapi.so -print -quit 2>/dev/null | grep -q .; then
  echo "[ERROR] OPP proto library was not generated under ${opp_root}/op_graph/lib" >&2
  exit 1
fi
if [[ ! -s "${es_lib_dir}/libes_custom.so" || ! -f "${es_generated_code_dir}/es_custom_ops.py" ]]; then
  echo "[ERROR] ES Python package or ES shared library was not generated" >&2
  exit 1
fi
if [[ ! -s "${launcher_lib}" ]]; then
  echo "[ERROR] precompiled Add launcher was not generated: ${launcher_lib}" >&2
  exit 1
fi

echo "[INFO] Stage the generated ES Python wrapper without network access"
rm -rf "${es_python_package_dir}"
mkdir -p "${es_python_package_dir}/es_custom"
cp "${sample_dir}/python/es_custom/__init__.py" "${es_python_package_dir}/es_custom/"
cp "${es_generated_code_dir}"/*.py "${es_python_package_dir}/es_custom/"

# OPP 根目录供 C++ REG_OP 原型发现；plugin 目录供 GE Python custom-op loader 发现。
export ASCEND_CUSTOM_OPP_PATH="${opp_root}:${plugin_dir}${ASCEND_CUSTOM_OPP_PATH:+:${ASCEND_CUSTOM_OPP_PATH}}"
export PYTHONPATH="${es_python_package_dir}${PYTHONPATH:+:${PYTHONPATH}}"
export LD_LIBRARY_PATH="${es_lib_dir}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
export PYTHON_ATTACHED_STREAM_ADD_LAUNCHER="${launcher_lib}"

echo "[INFO] Run the Python attached-stream Add self-checks (two same-graph runs on an attached stream) on GE Session"
set +e
python3 "${sample_dir}/src/run.py" 2>&1 | tee "${log_file}"
run_status=${PIPESTATUS[0]}
set -e
if [[ "${run_status}" -ne 0 ]]; then
  echo "[ERROR] run.py exited with status ${run_status}" >&2
  exit 1
fi

# 机制证据（分别核对）：
# 1) 至少一次辅流下发。静态下沉时任务在模型加载阶段录制，两次执行均可重放该任务。
# 2) 每条标记的 key 都是 eager_aux，且 aux 地址不等于 main 地址（确实下发到了另一条流）；
# 3) 总体 PASS 单独核对。
expect_present() {
  local pattern="$1"; local label="$2"
  if ! grep -Fq "${pattern}" "${log_file}"; then
    echo "[ERROR] ${label}: expected marker missing: ${pattern}" >&2
    exit 1
  fi
}
expect_present "PYTHON_ATTACHED_STREAM_EXECUTE_LAUNCHED=1" "attached-stream launch"
expect_present "PYTHON_ATTACHED_STREAM_MODULE_LOADED=1" "plugin module load"
bad_launches="$(grep -E "PYTHON_ATTACHED_STREAM_EXECUTE_LAUNCHED=1" "${log_file}" | grep -vcE "key=eager_aux main=[0-9]+ aux=[0-9]+" || true)"
same_stream="$(grep -E "PYTHON_ATTACHED_STREAM_EXECUTE_LAUNCHED=1" "${log_file}" | awk '{split($3,m,"="); split($4,a,"="); if (m[2]==a[2]) c++} END {print c+0}')"
if [[ "${bad_launches}" -ne 0 || "${same_stream}" -ne 0 ]]; then
  echo "[ERROR] attached-stream launch markers malformed (${bad_launches}) or aux==main (${same_stream})" >&2
  exit 1
fi
expect_present "PASS: 2 cases (first run, second run)" "overall self-check"

echo "[INFO] Python attached-stream Add sample PASS"
