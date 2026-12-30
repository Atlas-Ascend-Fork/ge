#!/bin/bash
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

set -e
date +"build begin: %Y-%m-%d %H:%M:%S"

BASEPATH=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 1
OUTPUT_PATH="${BASEPATH}/output"
BUILD_RELATIVE_PATH="build"
BUILD_PATH="${BASEPATH}/${BUILD_RELATIVE_PATH}/"
PYTHON_PATH=python3
RULE_LAUNCH_ARG=""

# MDC build para
ENABLE_BUILD_DEVICE=ON
ENABLE_MOD_EXT=OFF
CMAKE_TOOLCHAIN_FILE=""
MDC_BUILD_COMPONENT=""
CMAKE_TOOLCHAIN_PREFIX="${BASEPATH}/../cmake/toolchain"

# print usage message
usage() {
  echo "Usage:"
  echo "bash build.sh [-h | --help] [-v | --verbose] [-j<N>] [-f <FILE>]"
  echo "              [--ge_compiler] [--ge_executor]  [--dflow]"
  echo "              [--build-type=<TYPE>]"
  echo "              [--output_path=<PATH>] [--cann_3rd_lib_path=<PATH>]"
  echo "              [--python_path=<PATH>]"
  echo "              [--enable-sign] [--sign-script=<PATH>]"
  echo "              [--asan] [--cov]"
  echo ""
  echo "Options:"
  echo "    -h, --help        Print usage"
  echo "    -v, --verbose     Show detailed build commands during the build process"
  echo "    -j<N>             Set the number of threads used for building GE, default is the number of logical processors in /proc/cpuinfo"
  echo "    -f <FILE>         Read changed paths, one path per line; spaces within paths are preserved"
  echo "    --ge_compiler   Build ge-compiler package with kernel bin (compiler/, parser/, api/atc, host dflow/runner)"
  echo "    --ge_executor   Build ge-executor package with kernel bin (runtime/, base/, graph_metadef/, api/acl, host dflow/base & deployer)"
  echo "    --dflow         Build dflow-executor package with kernel bin (device-side dflow/udf & dflow/deployer/daemon; host dflow/runner belongs to --ge_compiler)"
  echo "    --pkg-type=<TYPE>"
  echo "                   Specify package type (TYPE option: run/rpm/deb), Default: run"
  echo "    --asan            Enable AddressSanitizer"
  echo "    --cov             Enable Coverage"
  echo "    --build-type=<TYPE>"
  echo "                      Specify build type (TYPE option: Release/Debug), Default: Release"
  echo "    --output_path=<PATH>"
  echo "                      Set output path, default ./output"
  echo "    --cann_3rd_lib_path=<PATH>"
  echo "                      Set third_party package install path, default ./output/third_party"
  echo "    --python_path=<PATH>"
  echo "                      Set python path, for example:/usr/local/bin/python3.9, default python3"
  echo "    --enable-sign"
  echo "                      Enable sign device package"
  echo "    --sign-script=<PATH>"
  echo "                      Set custom sign script path to <PATH>"
  echo "    --version=<VERSION>"
  echo "                      Set sign version to <VERSION>"
  echo ""
}

# check value of build-type option
# usage: check_build_type build-type
check_build_type() {
  arg_value="$1"
  if [ "X$arg_value" != "XRelease" ] && [ "X$arg_value" != "XDebug" ]; then
    echo "Invalid value $arg_value for option --$2"
    usage
    exit 1
  fi
}

# check value of pkg-type option
# usage: check_pkg_type pkg-type
check_pkg_type() {
  arg_value="$1"
  if [ "X$arg_value" != "Xrun" ] && [ "X$arg_value" != "Xrpm" ] && [ "X$arg_value" != "Xdeb" ]; then
    echo "Invalid value $arg_value for option --$2"
    usage
    exit 1
  fi
}

parse_cmake_extra_args() {
    echo "Parse cmake extra args."
    # para check
    local args_str="$1"
    if [[ -z "$args_str" ]]; then
        echo "The parsed parameter string is empty."
        return 0
    fi

    if [[ "$args_str" == *$'\n'* || "$args_str" == *$'\r'* ]]; then
        echo "Invalid --extra-cmake-args: expected a single line of comma-separated key=value pairs." >&2
        return 1
    fi
    IFS=',' read -ra kv_pairs <<< "$args_str"

    for kv_pair in "${kv_pairs[@]}"; do
        if [[ -z "$kv_pair" ]]; then
            continue
        fi

        if [[ "$kv_pair" != *=* ]]; then
            echo "invalid key=value parameter: $kv_pair" >&2
            return 1
        fi
        local key="${kv_pair%%=*}"
        local value="${kv_pair#*=}"

        case "$key" in
            "ENABLE_BUILD_DEVICE")
                if [[ "${value^^}" =~ ^(0|OFF|NO|FALSE|N|IGNORE)?$ ||
                      "$value" == NOTFOUND || "$value" == *-NOTFOUND ]]; then
                    ENABLE_BUILD_DEVICE=OFF
                else
                    ENABLE_BUILD_DEVICE=ON
                fi
                echo "[MDC compile] Set ENABLE_BUILD_DEVICE to ${ENABLE_BUILD_DEVICE}."
                ;;
            "USE_CXX11_ABI")
                USE_CXX11_ABI="$value"
                echo "[MDC compile] Set USE_CXX11_ABI to ${USE_CXX11_ABI}."
                ;;
            "ENABLE_MOD_EXT")
                ENABLE_MOD_EXT="$value"
                echo "[MDC compile] Set ENABLE_MOD_EXT to ${ENABLE_MOD_EXT}."
                ;;
            "CMAKE_TOOLCHAIN_FILE")
                CMAKE_TOOLCHAIN_FILE="${CMAKE_TOOLCHAIN_PREFIX}/${value}"
                export LLVM_PATH="${BASEPATH}/../build/bin/os/pegasus_llvm_libs/pegasus_llvm_x86_ubuntu_22_04_adk/hcc_arm64le_llvm/bin"
                echo "[MDC compile] Set CMAKE_TOOLCHAIN_FILE to ${CMAKE_TOOLCHAIN_FILE}."
                ;;
            *)
                echo "invalid parameter key: $key" >&2
                return 1
                ;;
        esac
    done

    if [[ -n "$USE_CXX11_ABI" ]]; then
        lower_abi=$(echo "$USE_CXX11_ABI" | tr '[:upper:]' '[:lower:]')
        if [[ "$lower_abi" == "on" || "$USE_CXX11_ABI" == "1" ]]; then
            USE_CXX11_ABI=1
        elif [[ "$lower_abi" == "off" || "$USE_CXX11_ABI" == "0" ]]; then
            USE_CXX11_ABI=0
        fi
    fi
}

append_build_component() {
  if [ -z "${BUILD_COMPONENT}" ]; then
    BUILD_COMPONENT="$1"
  else
    BUILD_COMPONENT+=";$1"
  fi
}

# parse and set options
checkopts() {
  VERBOSE=""
  THREAD_NUM=$(grep -c ^processor /proc/cpuinfo)

  ENABLE_SIGN="off"
  CUSTOM_SIGN_SCRIPT=""
  VERSION_INFO="9.3.0"

  OUTPUT_PATH="${BASEPATH}/output"
  CANN_3RD_LIB_PATH="${BASEPATH}/output/third_party"
  BUILD_METADEF="on"
  CMAKE_BUILD_TYPE="Release"

  PACKAGE_TYPE="run"

  BUILD_COMPONENT=""
  BUILD_COMPONENT_COMPILER="ge-compiler"
  BUILD_COMPONENT_EXECUTOR="ge-executor"
  BUILD_COMPONENT_DFLOW="dflow-executor"
  BUILD_OUT_PATH="${BASEPATH}/build_out"

  # Process the options
  parsed_args=$(getopt -a -o j:hvf: -l help,verbose,ge_compiler,ge_executor,dflow,asan,tsan,cov,rule_launch:,cann_3rd_lib_path:,extra-cmake-args:,output_path:,build_type:,build-type:,pkg-type:,python_path:,enable-sign,sign-script:,version: -- "$@") || {
    usage
    exit 1
  }

  eval set -- "$parsed_args"

  while true; do
    case "$1" in
      -h | --help)
        usage
        exit 0
        ;;
      -j)
        if [[ ! "$2" =~ ^[1-9][0-9]*$ ]]; then
          usage
          echo "Error: Invalid thread count '$2' for option '$1', expected a positive integer"
          exit 1
        fi
        THREAD_NUM="$2"
        shift 2
        ;;
      -v | --verbose)
        VERBOSE="--verbose"
        shift
        ;;
      --ge_compiler)
        ENABLE_GE_COMPILER_PKG="on"
        MDC_BUILD_COMPONENT=${BUILD_COMPONENT_COMPILER}
        append_build_component ${BUILD_COMPONENT_COMPILER}
        shift
        ;;
      --ge_executor)
        ENABLE_GE_EXECUTOR_PKG="on"
        MDC_BUILD_COMPONENT=${BUILD_COMPONENT_EXECUTOR}
        append_build_component ${BUILD_COMPONENT_EXECUTOR}
        shift
        ;;
      --dflow)
        ENABLE_DFLOW_EXECUTOR_PKG="on"
        append_build_component ${BUILD_COMPONENT_DFLOW}
        shift
        ;;
      --asan)
        ENABLE_ASAN="on"
        shift
        ;;
      --tsan)
        ENABLE_TSAN="on"
        shift
        ;;
      --cov)
        ENABLE_GCOV="on"
        shift
        ;;
      --cann_3rd_lib_path)
        if [ -z "$2" ] || [[ "$2" == -* ]]; then
          usage
          echo "Error: Option '$1' requires a non-empty path"
          exit 1
        fi
        if ! CANN_3RD_LIB_PATH="$(realpath -m -- "$2")"; then
          usage
          echo "Error: Invalid path '$2' for option '$1'"
          exit 1
        fi
        shift 2
        ;;
      --output_path)
        if [ -z "$2" ] || [[ "$2" == -* ]]; then
          usage
          echo "Error: Option '$1' requires a non-empty path"
          exit 1
        fi
        if ! OUTPUT_PATH="$(realpath -m -- "$2")"; then
          usage
          echo "Error: Invalid path '$2' for option '$1'"
          exit 1
        fi
        shift 2
        ;;
      --build-type)
        check_build_type "$2" build-type
        CMAKE_BUILD_TYPE="$2"
        shift 2
        ;;
      --pkg-type)
        check_pkg_type "$2" pkg-type
        PACKAGE_TYPE="$2"
        shift 2
        ;;
      --extra-cmake-args)
        parse_cmake_extra_args "$2"
        shift 2
        ;;
      --python_path)
        if [ -z "$2" ] || [[ "$2" == -* ]]; then
          usage
          echo "Error: Option '$1' requires a non-empty value"
          exit 1
        fi
        PYTHON_PATH="$2"
        shift 2
        ;;
      --enable-sign)
        ENABLE_SIGN="on"
        shift
        ;;
      --sign-script)
        if [ -z "$2" ] || [[ "$2" == -* ]]; then
          usage
          echo "Error: Option '$1' requires a non-empty path"
          exit 1
        fi
        if ! CUSTOM_SIGN_SCRIPT="$(realpath -- "$2")"; then
          usage
          echo "Error: Path '$2' for option '$1' does not exist"
          exit 1
        fi
        shift 2
        ;;
      --version)
        if [ -z "$2" ] || [[ "$2" == -* ]]; then
          usage
          echo "Error: Option '$1' requires a non-empty value"
          exit 1
        fi
        VERSION_INFO=$2
        shift 2
        ;;
      --rule_launch)
        RULE_LAUNCH_ARG="$2"
        shift 2
        ;;
      -f)
        CHANGED_FILES_FILE="$2"
        if [ ! -f "$CHANGED_FILES_FILE" ]; then
          echo "Error: File $CHANGED_FILES_FILE not found"
          exit 1
        fi
        CHANGED_FILES=$(cat "$CHANGED_FILES_FILE")
        shift 2
        ;;
      --)
        shift
        if [ $# -ne 0 ]; then
          echo "ERROR: Undefined parameter detected: $*"
          usage
          exit 1
        fi
        break
        ;;
      *)
        echo "Undefined option: $1"
        usage
        exit 1
        ;;
    esac
  done

  if [ -n "$ASCEND_HOME_PATH" ]; then
    ASCEND_INSTALL_PATH="$ASCEND_HOME_PATH"
  else
    echo "Error: No environment variable 'ASCEND_HOME_PATH' was found, please check the cann environment configuration."
    exit 1
  fi

  # dflow-executor子包依赖ge-executor包，所以不能同时编译
  if [ "X$ENABLE_GE_COMPILER_PKG" != "Xon" ] && [ "X$ENABLE_GE_EXECUTOR_PKG" != "Xon" ] && [ "X$ENABLE_DFLOW_EXECUTOR_PKG" != "Xon" ]; then
    ENABLE_GE_COMPILER_PKG="on"
    ENABLE_GE_EXECUTOR_PKG="on"
    ENABLE_DFLOW_EXECUTOR_PKG="on"
    BUILD_COMPONENT="${BUILD_COMPONENT_COMPILER};${BUILD_COMPONENT_EXECUTOR};${BUILD_COMPONENT_DFLOW}"
  fi

  set +e
  python_full_path=$(which "${PYTHON_PATH}")
  set -e
  if [ -z "${python_full_path}" ]; then
    echo "Error: python_path=${PYTHON_PATH} does not exist"
    exit 1
  else
    PYTHON_PATH=${python_full_path}
    echo "use python: ${PYTHON_PATH}"
  fi
}

# check if changed files only include docs/, examples/ or README.md
# Pass the newline-delimited contents of the -f file as one argument.
check_changed_files() {
  local changed_files="$1"
  local skip_build=true
  local has_path=false

  # if no changed files provided, return false (don't skip build)
  if [ -z "$changed_files" ]; then
    return 1
  fi

  # check each changed file
  local file
  while IFS= read -r file; do
    # remove leading/trailing spaces and quotes
    file=$(echo "$file" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//;s/^"//;s/"$//')

    [ -n "$file" ] || continue
    has_path=true

    # Root project guides and their English translations are documentation-only.
    if echo "$file" | grep -Eqi '^(README|CONTRIBUTING|AGENTS)(_en)?\.md$'; then
      continue
    fi

    # check if file is in docs/ directory
    if echo "$file" | grep -q "^docs/"; then
      continue
    fi

    # check if file is in examples/ directory
    if echo "$file" | grep -q "^examples/"; then
      continue
    fi

    # check if file is in .gitcode/ directory
    if echo "$file" | grep -q "^\.gitcode/"; then
      continue
    fi

    # check if file is in .claude/ directory
    if echo "$file" | grep -q "^\.claude/"; then
      continue
    fi

    # check if file is in .opencode/ directory
    if echo "$file" | grep -q "^\.opencode/"; then
      continue
    fi

    # if any file doesn't match the above patterns, don't skip build
    skip_build=false
    break
  done <<< "$changed_files"

  if [ "$has_path" = true ] && [ "$skip_build" = true ]; then
    echo "[INFO] Changed files only contain docs/, examples/, .gitcode/, .claude/, .opencode/, root README, CONTRIBUTING or AGENTS guides, skipping build."
    echo "[INFO] Changed files: $changed_files"
    return 0
  fi

  return 1
}

mk_dir() {
  local create_dir="$1"  # the target to make
  mkdir -pv "${create_dir}"
  echo "created ${create_dir}"
}

move_pkg() {
  local component="$1"
  local pkg_name="$2"
  if [ -f "${OUTPUT_PATH}/${pkg_name}" ]; then
    mv "${OUTPUT_PATH}/${pkg_name}" "${BUILD_OUT_PATH}/"
  else
    mv "${OUTPUT_PATH}"/cann-"${component}"*.run "${BUILD_OUT_PATH}/${pkg_name}"
  fi
}

copy_pkg() {
  local component="$1"
  if [ "${ENABLE_BUILD_DEVICE}" = "ON" ]; then
    mv "${OUTPUT_PATH}"/cann-"${component}"_*.run "${BUILD_OUT_PATH}/"
  elif [ -z "${CMAKE_TOOLCHAIN_FILE}" ]; then
    if [ -f "/etc/lsb-release" ]; then
      ubuntu_version=$(grep -E '^DISTRIB_RELEASE=' /etc/lsb-release | cut -d'=' -f2 | xargs)
      ubuntu_version="ubuntu${ubuntu_version}"
      move_pkg "${component}" "cann-${component}-${VERSION_INFO}-${ubuntu_version}.x86_64.run"
    else
      echo "Error: operate environment is not ubuntu."
      exit 1
    fi
  else
    move_pkg "${component}" "cann-${component}-${VERSION_INFO}-aoskernel.aarch64.run"
  fi
}

execute_command() {
  if ! "$@"; then
    echo "Failed command: $*"
    exit 1
  fi
}

build_pkg() {
  echo "Create build directory and build GE";
  IFS=';' read -ra COMPONENTS <<< "${BUILD_COMPONENT}"

  for component in "${COMPONENTS[@]}"; do
    build_single_pkg "${component}" || { echo "GE build failed: ${component}."; exit 1; }
  done

  if [ "${PACKAGE_TYPE}" = "run" ]; then
    ls -l "${BUILD_OUT_PATH}"/cann-*.run && echo "GE package success!"
  else
    echo "GE package success!"
  fi
}

build_single_pkg() {
  local component="$1"
  local component_build_path="${BUILD_PATH}/${component}"
  mk_dir "${component_build_path}"
  echo "===== Build GE package: ${component} (pid $$) ====="
  cd "${component_build_path}" || return 1
  local cmake_args=(
    "-DBUILD_OPEN_PROJECT=True"
    "-DENABLE_OPEN_SRC=True"
    "-DENABLE_ASAN=${ENABLE_ASAN}"
    "-DENABLE_TSAN=${ENABLE_TSAN}"
    "-DENABLE_GCOV=${ENABLE_GCOV}"
    "-DBUILD_METADEF=${BUILD_METADEF}"
    "-DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE}"
    "-DCMAKE_POLICY_VERSION_MINIMUM=3.5"
    "-DCMAKE_INSTALL_PREFIX=${OUTPUT_PATH}"
    "-DASCEND_INSTALL_PATH=${ASCEND_INSTALL_PATH}"
    "-DCANN_3RD_LIB_PATH=${CANN_3RD_LIB_PATH}"
    "-DHI_PYTHON=${PYTHON_PATH}"
    "-DFORCE_REBUILD_CANN_3RD=False"
    "-DCANN_PACKAGES=${component}"
    "-DCMAKE_FIND_DEBUG_MODE=OFF"
    "-DENABLE_SIGN=${ENABLE_SIGN}"
    "-DCUSTOM_SIGN_SCRIPT=${CUSTOM_SIGN_SCRIPT}"
    "-DPACKAGE_TYPE=${PACKAGE_TYPE}"
    "-DENABLE_BUILD_DEVICE=${ENABLE_BUILD_DEVICE}"
    "-DLLVM_PATH=${LLVM_PATH}"
    "-DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE}"
    "-DENABLE_MOD_EXT=${ENABLE_MOD_EXT}"
  )
  if [ -n "${USE_CXX11_ABI}" ]; then
    cmake_args+=("-DUSE_CXX11_ABI=${USE_CXX11_ABI}")
  fi
  if [ -n "${RULE_LAUNCH_ARG}" ]; then
    cmake_args+=("-DRULE_LAUNCH=${RULE_LAUNCH_ARG}")
  fi
  execute_command cmake "${cmake_args[@]}" "${BASEPATH}"
  execute_command cmake --build . --config "${CMAKE_BUILD_TYPE}" --target "${component}" --parallel "${THREAD_NUM}" ${VERBOSE:+"${VERBOSE}"}
  execute_command cpack -C "${CMAKE_BUILD_TYPE}"
  if [ "${PACKAGE_TYPE}" = "run" ]; then
    copy_pkg "${component}" || return 1
  fi
  echo "===== GE package success: ${component} ====="
}

main() {
  cd "${BASEPATH}" || exit 1
  checkopts "$@"

  # check if changed files only contain docs/, examples/ or README.md
  if [ -n "$CHANGED_FILES" ]; then
    if check_changed_files "$CHANGED_FILES"; then
      exit 200
    fi
  fi

  env
  g++ -v

  echo "---------------- Build GE package ----------------"
  mk_dir "${OUTPUT_PATH}"
  mk_dir "${BUILD_OUT_PATH}"
  mk_dir "${OUTPUT_PATH}/package"
  build_pkg || { echo "GE build failed."; exit 1; }
  echo "---------------- GE build finished ----------------"
  date +"build end: %Y-%m-%d %H:%M:%S"
}

main "$@"
