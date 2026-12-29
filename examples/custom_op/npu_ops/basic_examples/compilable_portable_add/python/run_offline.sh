#!/usr/bin/env bash
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
# Python Eager 编译型 Add 离线入口（Python Portable 跨进程恢复）：
#   1. 构建 OPP 原型库和 ES 构图包；
#   2. Python ES 构图导出 AIR；
#   3. pyatc（在当前 python3 进程内运行 ATC，与前后两步共用同一解释器）导入 Python 插件：图编译期调用 compile（BiSheng 编译 kernel），保存 OM 时调用 serialize；
#   4. 独立 pyacl 进程加载 OM：框架从 OM 内嵌源码恢复 Python 算子并调用 deserialize 恢复 binary，
#      V1 下沉路径在加载期调用 Python execute 录制任务，再用两组数据重放任务并逐元素校验。
# 第 4 步刻意不带 Python 插件目录，证明执行期依赖的 binary 来自 OM 而不是源码目录。
# 退出码：0 全部通过，1 构建/执行/校验失败，2 前置环境缺失。

set -euo pipefail

if [[ $# -eq 1 && ( "$1" == "-h" || "$1" == "--help" ) ]]; then
  echo "Usage: bash run_offline.sh (optional environment: SOC_VERSION, DEVICE_ID)"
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
for command_name in cmake python3 bisheng llvm-objcopy; do
  if ! command -v "${command_name}" >/dev/null 2>&1; then
    echo "[ERROR] required command not found: ${command_name}" >&2
    exit 2
  fi
done
if ! python3 -c "import ge.pyatc" >/dev/null 2>&1; then
  echo "[ERROR] ge.pyatc is not importable; source the CANN set_env.sh that ships pyatc" >&2
  exit 2
fi

sample_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
build_dir="${sample_dir}/build/offline"
output_dir="${build_dir}/output"
air_path="${output_dir}/python_eager_compilable_add.air"
om_path="${output_dir}/python_eager_compilable_add.om"
opp_root="${sample_dir}/output/offline"
plugin_dir="${sample_dir}/src/ge"
es_lib_dir="${build_dir}/es_output/lib64"
es_generated_code_dir="${build_dir}/es_custom_build/generated_code"
es_python_package_dir="${build_dir}/python_package"
atc_log="${build_dir}/offline_compile.log"
run_log="${build_dir}/offline_run.log"
soc_version="${SOC_VERSION:-Ascend910B1}"

echo "[INFO] Configure and build the OPP proto and ES wrapper"
cmake -S "${sample_dir}" -B "${build_dir}" -DCMAKE_BUILD_TYPE=Release "-DOPP_OUTPUT_PATH=${opp_root}"
cmake --build "${build_dir}" --target install_es_custom --parallel

if ! find "${opp_root}/op_graph/lib" -name libcust_opapi.so -print -quit 2>/dev/null | grep -q .; then
  echo "[ERROR] OPP proto library was not generated under ${opp_root}/op_graph/lib" >&2
  exit 1
fi
if [[ ! -s "${es_lib_dir}/libes_custom.so" || ! -f "${es_generated_code_dir}/es_custom_ops.py" ]]; then
  echo "[ERROR] ES Python package or ES shared library was not generated" >&2
  exit 1
fi

echo "[INFO] Stage the generated ES Python wrapper without network access"
rm -rf "${es_python_package_dir}"
mkdir -p "${es_python_package_dir}/es_custom"
cp "${sample_dir}/python/es_custom/__init__.py" "${es_python_package_dir}/es_custom/"
cp "${es_generated_code_dir}"/*.py "${es_python_package_dir}/es_custom/"
export PYTHONPATH="${es_python_package_dir}${PYTHONPATH:+:${PYTHONPATH}}"
export LD_LIBRARY_PATH="${es_lib_dir}${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"

mkdir -p "${output_dir}"

echo "[INFO] Step 1/3: export AIR with the Python ES graph builder"
rm -f "${air_path}" "${om_path}"
python3 "${sample_dir}/src/build_graph.py"
if [[ ! -s "${air_path}" ]]; then
  echo "[ERROR] AIR was not generated: ${air_path}" >&2
  exit 1
fi

# ATC 需要交付件的两半：OPP 根目录供 C++ REG_OP 原型发现，Python 目录供 custom-op loader 发现并执行
# compile / serialize。Python 插件会把本文件（含 kernel 源码路径）作为 deployment artifact 打入 OM。
echo "[INFO] Step 2/3: compile AIR with pyatc (in-process ATC); Python compile and serialize callbacks are expected"
export ASCEND_CUSTOM_OPP_PATH="${opp_root}:${plugin_dir}${ASCEND_CUSTOM_OPP_PATH:+:${ASCEND_CUSTOM_OPP_PATH}}"
export PYTHON_EAGER_COMPILABLE_ADD_BUILD_DIR="${build_dir}/python_compile"
set +e
python3 -m ge.pyatc --model="${air_path}" --framework=1 --output="${om_path%.*}" --soc_version="${soc_version}" 2>&1 | tee "${atc_log}"
atc_status=${PIPESTATUS[0]}
set -e
if [[ "${atc_status}" -ne 0 || ! -s "${om_path}" ]]; then
  echo "[ERROR] pyatc failed (status ${atc_status}) or OM was not generated: ${om_path}" >&2
  exit 1
fi
for pattern in "PY_EAGER_MODULE_LOADED=1" "PY_EAGER_COMPILE_DONE=1" "PY_EAGER_SERIALIZE_DONE=1"; do
  if ! grep -Fq "${pattern}" "${atc_log}"; then
    echo "[ERROR] ATC log is missing expected marker: ${pattern}" >&2
    exit 1
  fi
done
if grep -Fq "PY_EAGER_EXECUTE_LAUNCHED=1" "${atc_log}"; then
  echo "[ERROR] ATC stage must not launch the kernel (execute ran during compilation)" >&2
  exit 1
fi

# 第 3 步刻意只保留 OPP 根目录：执行进程不再能从源码目录导入 Python 插件，
# 算子定义与 kernel binary 都必须来自 OM（框架从内嵌源码恢复算子后调用 deserialize）。
echo "[INFO] Step 3/3: load OM in a separate pyacl process without the Python plugin directory"
export ASCEND_CUSTOM_OPP_PATH="${opp_root}"
unset PYTHON_EAGER_COMPILABLE_ADD_BUILD_DIR
set +e
DEVICE_ID="${DEVICE_ID:-0}" python3 "${sample_dir}/src/run_model.py" "${om_path}" 2>&1 | tee "${run_log}"
run_status=${PIPESTATUS[0]}
set -e
if [[ "${run_status}" -ne 0 ]]; then
  echo "[ERROR] OM runner exited with status ${run_status}" >&2
  exit 1
fi
expect_count() {
  local pattern="$1"; local expected="$2"; local label="$3"
  local actual
  actual="$(grep -Fc "${pattern}" "${run_log}" || true)"
  if [[ "${actual}" -ne "${expected}" ]]; then
    echo "[ERROR] ${label}: expected exactly ${expected} occurrence(s) of ${pattern}, got ${actual}" >&2
    exit 1
  fi
}
# execute 下发次数取决于 GE 执行路径，属实现细节，仅作参考输出，不作为失败条件。
report_count() {
  local pattern="$1"; local hint="$2"; local label="$3"
  local actual
  actual="$(grep -Fc "${pattern}" "${run_log}" || true)"
  echo "[INFO] ${label}: ${actual} (reference only; expected ~${hint}, depends on GE execution path)"
}
expect_count "PY_EAGER_DESERIALIZE_DONE=1" 1 "OM load deserialize callback"
# V1 下沉路径下模型加载期录制一次 execute，之后 aclmdlExecute 重放已录制 task；具体次数属执行路径细节，
# 仅作信息输出。数据校验仍为 2 次。
report_count "PY_EAGER_EXECUTE_LAUNCHED=1" 1 "Python execute at OM load (task recording; replays do not re-enter)"
if grep -Fq "PY_EAGER_COMPILE_DONE=1" "${run_log}"; then
  echo "[ERROR] execution stage must not recompile the kernel (binary should come from OM)" >&2
  exit 1
fi
if ! grep -Fq "PY_EAGER_OFFLINE_OM=PASS" "${run_log}"; then
  echo "[ERROR] OM runner did not report PASS" >&2
  exit 1
fi

echo "[INFO] Python eager-compilable Add offline sample PASS (compile+serialize with pyatc, deserialize+execute in pyacl process)"
