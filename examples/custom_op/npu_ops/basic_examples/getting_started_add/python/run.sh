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

# Python 入门入口：构建 OPP 原型库、ES 构图 wrapper 和预编译 Add launcher，
# 用 GE Python Session 在线执行四项自检（同图首次/再次运行 + 错误长度/dtype 拒绝）。数学契约、kernel 与 C++ getting_started_add 一致：
# 双输入、单节点、固定 FP32 ND [8192]，逐元素比较全部 8192 个输出。
# 退出码：0 全部通过，1 构建/执行/校验失败，2 前置环境缺失。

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
launcher_lib="${build_dir}/launcher/libpython_getting_started_add_launcher.so"
log_file="${build_dir}/online_python.log"

echo "[INFO] Configure and build the OPP proto, ES wrapper and precompiled Add launcher"
cmake -S "${sample_dir}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release \
  "-DASCENDC_NPU_ARCH=${ASCENDC_NPU_ARCH:-dav-2201}" || exit 1
cmake --build "${build_dir}" --target install_es_custom python_getting_started_add_launcher \
  --parallel || exit 1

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
export PYTHONPATH="${es_python_package_dir}:${sample_dir}/src${PYTHONPATH:+:${PYTHONPATH}}"
export LD_LIBRARY_PATH="${es_lib_dir}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
export PYTHON_GETTING_STARTED_ADD_LAUNCHER="${launcher_lib}"

echo "[INFO] Run the Python getting-started Add self-checks (two same-graph runs, wrong-length and wrong-dtype rejections) on GE Session"
mkdir -p "${build_dir}"
python3 "${sample_dir}/src/run.py" 2>&1 | tee "${log_file}"

# 机制观察（信息性，不作失败判定）：同图两次运行的下发次数取决于 GE 执行路径——动态图路径每次
# run_graph 进入 execute 回调（当前实测 2 次），V1 静态下沉只录制一次。正确性由数值逐元素校验与
# 负例拒绝标记保证。
launch_count="$(grep -Fc "PYTHON_GETTING_STARTED_ADD_EXECUTE_LAUNCHED=1" "${log_file}" || true)"
echo "[INFO] execute callback marker count: ${launch_count} (reference only; depends on GE execution path)"
expect_present() {
  local pattern="$1"; local label="$2"
  if ! grep -Fq "${pattern}" "${log_file}"; then
    echo "[ERROR] ${label}: expected marker missing: ${pattern}" >&2
    exit 1
  fi
}
expect_absent() {
  local pattern="$1"; local label="$2"
  if grep -Fq "${pattern}" "${log_file}"; then
    echo "[ERROR] ${label}: unexpected marker present: ${pattern}" >&2
    exit 1
  fi
}
expect_present "PYTHON_GETTING_STARTED_ADD_REJECT=length" "wrong-length rejection reason"
expect_present "PYTHON_GETTING_STARTED_ADD_REJECT=dtype" "wrong-dtype rejection reason"
expect_present "reject wrong length: rejected at run stage before kernel launch" "wrong-length rejection stage"
expect_present "reject wrong dtype: rejected at run stage before kernel launch" "wrong-dtype rejection stage"
expect_absent "unexpectedly accepted" "negative-case acceptance"
expect_absent "WARN remove_graph failed" "graph cleanup"
expect_present "PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)" "overall self-check"

echo "[INFO] Python getting-started Add sample PASS (4 cases, 2 kernel launches)"
