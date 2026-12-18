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
date +"test begin: %Y-%m-%d %H:%M:%S"

BASEPATH=$(cd "$(dirname $0)/.."; pwd)
OUTPUT_PATH="${BASEPATH}/output"
BUILD_RELATIVE_PATH="build_ut"
BUILD_PATH="${BASEPATH}/${BUILD_RELATIVE_PATH}"
echo "PYTHONPATH:${PYTHONPATH}"
echo "LD_LIBRARY_PATH:${LD_LIBRARY_PATH}"
echo "LD_PRELOAD:${LD_PRELOAD}"
echo "ASCEND_OPP_PATH:${ASCEND_OPP_PATH}"
unset LD_LIBRARY_PATH
unset PYTHONPATH
# delete ascend dir in LD_LIBRARY_PATH for test
export LD_LIBRARY_PATH=$(echo "$LD_LIBRARY_PATH" | sed -e 's/:*[^:]*Ascend[^:]*:*//g' -e 's/^://' -e 's/:$//')
export LD_LIBRARY_PATH=$(echo "$LD_LIBRARY_PATH" | sed -e 's/:*[^:]*cann[^:]*:*//g' -e 's/^://' -e 's/:$//')
unset LD_PRELOAD
unset ASCEND_OPP_PATH
# Disable CANN asc_dumper signal capture by default under unset LD_LIBRARY_PATH to avoid
# secondary missing-library noise on crash, and avoid multi-GB core files unless opted in.
export ASCEND_COREDUMP_SIGNAL="${ASCEND_COREDUMP_SIGNAL:-none}"
if [ "${GE_TEST_KEEP_CORE:-0}" != "1" ]; then
  ulimit -c 0 2>/dev/null || true
fi
echo "PYTHONPATH:${PYTHONPATH}"
echo "LD_LIBRARY_PATH:${LD_LIBRARY_PATH}"
echo "LD_PRELOAD:${LD_PRELOAD}"
echo "ASCEND_OPP_PATH:${ASCEND_OPP_PATH}"

# print usage message
usage() {
  echo "Usage:"
  echo "bash run_test.sh [-u | --ut] [-s | --st]"
  echo "                 [-c | --cov] [-j<N>] [-h | --help] [-v | --verbose]"
  echo "                 [--cann_3rd_lib_path=<PATH>]"
  echo ""
  echo "Options:"
  echo "    -u, --ut       Build all ut"
  echo "        =ge               Build all ge ut"
  echo "            =ge_common    Build ge common ut"
  echo "            =rt           Build ge runtime ut"
  echo "            =python       Build ge python ut"
  echo "            =parser       Build ge parser ut"
  echo "            =dflow        Build ge dflow ut"
  echo "        =engines          Build all engines ut"
  echo "            =fe           Build fusion engine ut"
  echo "            =tefusion      Build tefusion engine ut"
  echo "            =engine       Build acl ut, then fe, tefusion and hcce engine ut (hcce only on master/develop)"
  echo "            =dvpp         Build dvpp engine ut"
  echo "            =aicpu        Build aicpu engine ut"
  echo "            =ffts         Build ffts engine ut"
  echo "            =rts          Build rts engine ut"
  echo "            =hcce         Build hcce engine ut"
  echo "        =executor_c       Build executor_c ut"
  echo "        =autofuse_framework         Build autofuse_framework ut"
  echo "        =autofuse_ascendc_api       Build autofuse_ascendc_api ut"
  echo "    -s, --st       Build all st"
  echo "        =ge               Build all ge st"
  echo "            =ge_common    Build ge common st"
  echo "            =ge_common_atc Build ge common atc st"
  echo "            =rt           Build ge runtime st"
  echo "            =hetero       Build ge hetero st"
  echo "            =python       Build ge python st"
  echo "            =parser       Build ge parser st"
  echo "            =dflow        Build ge dflow st"
  echo "        =engines          Build all engines st"
  echo "            =fe           Build fusion engine st"
  echo "            =tefusion      Build tefusion engine st"
  echo "            =engine       Build fe, tefusion and hcce engine st (hcce only on master/develop)"
  echo "            =dvpp         Build dvpp engine st"
  echo "            =aicpu        Build aicpu engine st"
  echo "            =ffts         Build ffts engine st"
  echo "            =hcce         Build hcce engine st"
  echo "        =executor_c       Build executor_c st"
  echo "        =autofuse_framework         Build autofuse_framework st"
  echo "        =autofuse_ascendc_api       Build autofuse_ascendc_api st"
  echo "        =autofuse_e2e       Build autofuse_e2e st"
  echo "    -h, --help     Print usage"
  echo "    -c, --cov      Build ut/st with coverage tag"
  echo "                   Please ensure that the environment has correctly installed lcov, gcov, and genhtml."
  echo "                   and the version matched gcc/g++."
  echo "    -v, --verbose  Show detailed build commands during the build process"
  echo "    -j<N>          Set the number of threads used for building Parser, default 8"
  echo "    --cann_3rd_lib_path=<PATH>"
  echo "                   Set third_party package install path, default ./output/third_party"
  echo "    --asan=<true|false>"
  echo "                   Enable or disable AddressSanitizer (ASAN)"
  echo "                   x86: default enabled; arm: default disabled (with prompt)"
  echo ""
}


# $1: ENABLE_UT/ENABLE_ST
# $2: ENABLE_ST/ENABLE_UT
# $3: ENABLE_GE
# $4: ENABLE_ENGINES
# $5: input value of ut or st
check_on() {
  if [ "X$1" = "Xon" ]; then
    usage;
    exit 1
  elif [ "X$2" = "Xon" ]; then
    if [ "X$3" != "Xon" ] || [ "X$4" != "Xon" ] || [ -n "$5" ]; then
      usage
      exit 1
    fi
  fi
}


# Validate positive integer option value (1..2147483647)
validate_positive_int() {
  local opt="$1"
  local val="$2"
  case "${val}" in
    '' | *[!0-9]*)
      echo "Error: Invalid value '${val}' for option ${opt} (expected a positive integer)" >&2
      usage
      exit 1
      ;;
  esac
  local stripped="${val}"
  while [ "${#stripped}" -gt 1 ] && [ "${stripped#0}" != "${stripped}" ]; do
    stripped="${stripped#0}"
  done
  local overflow=0
  if [ "${#stripped}" -gt 10 ]; then
    overflow=1
  elif [ "${#stripped}" -eq 10 ]; then
    local head="${stripped%?}"
    local tail="${stripped#${head}}"
    if [ "${head}" -gt 214748364 ] || { [ "${head}" -eq 214748364 ] && [ "${tail}" -gt 7 ]; }; then
      overflow=1
    fi
  fi
  if [ "${stripped}" = "0" ] || [ "${overflow}" -ne 0 ]; then
    echo "Error: Invalid value '${val}' for option ${opt} (expected integer in 1..2147483647)" >&2
    usage
    exit 1
  fi
  PARSED_POSITIVE_INT="${stripped}"
}

# Validate non-empty path option and resolve cleanly
resolve_option_path() {
  local opt="$1"
  local raw="$2"
  local allow_missing="${3:-true}"
  local reject_spaces="${4:-false}"
  if [ -z "${raw}" ]; then
    echo "Error: Option ${opt} requires a non-empty path" >&2
    usage
    exit 1
  fi
  local resolved=""
  if [ "${allow_missing}" = "true" ]; then
    if realpath -m -- / >/dev/null 2>&1; then
      resolved="$(realpath -m -- "${raw}")" || { echo "Error: Failed to resolve path '${raw}' for ${opt}" >&2; exit 1; }
    else
      resolved="$(python3 -c 'import os, sys; print(os.path.realpath(sys.argv[1]))' "${raw}")" || { echo "Error: Failed to resolve path '${raw}' for ${opt}" >&2; exit 1; }
    fi
  else
    resolved="$(realpath -- "${raw}" 2>/dev/null)" || { echo "Error: Path '${raw}' for ${opt} cannot be resolved" >&2; exit 1; }
  fi
  if [ "${reject_spaces}" = "true" ]; then
    case "${resolved}" in
      *[[:space:]]*)
        echo "Error: Invalid ${opt} '${resolved}': spaces are not supported." >&2
        exit 1
        ;;
    esac
  fi
  printf '%s\n' "${resolved}"
}

# parse and set options
checkopts() {
  VERBOSE=""
  THREAD_NUM=16
  COVERAGE=""

  ENABLE_UT="off"
  ENABLE_ST="off"

  ENABLE_GE="off"
  ENABLE_GE_COMMON="off"
  ENABLE_GE_COMMON_ATC="off"
  ENABLE_RT="off"
  ENABLE_HETERO="off"
  ENABLE_PYTHON="off"
  ENABLE_PARSER="off"
  ENABLE_DFLOW="off"
  ENABLE_ENGINES="off"
  ENABLE_FE="off"
  ENABLE_TEFUSION="off"
  ENABLE_FFTS="off"
  ENABLE_RTS="off"
  ENABLE_HCCE="off"
  ENABLE_AICPU="off"
  ENABLE_DVPP="off"
  ENABLE_ST_WHOLE_PROCESS="off"
  ENABLE_GE_C="off"
  ENABLE_GE_AUTOFUSE="off"
  ENABLE_GE_AUTOFUSE_FRAMEWORK="off"
  ENABLE_GE_AUTOFUSE_ASCENDC_API="off"
  ENABLE_GE_AUTOFUSE_E2E="off"
  ENABLE_ACL_UT="off"

  ENABLE_GE_BENCHMARK="off"

  CANN_3RD_LIB_PATH="$BASEPATH/output/third_party"
  BUILD_METADEF="off"
  ASAN_MODE=""

  parsed_args=$(getopt -a -o u::s::cj:hvf: -l ut::,st::,process_st::,cov,help,verbose,cann_3rd_lib_path:,asan: -- "$@") || {
    usage
    exit 1
  }

  eval set -- "$parsed_args"

  while true; do
    case "$1" in
      -u | --ut)
        check_on "$ENABLE_UT" "$ENABLE_ST" "$ENABLE_GE" "$ENABLE_ENGINES" "$2"
        ENABLE_UT="on"
        case "$2" in
          "acl")
            ENABLE_ACL_UT="on"
            shift 2
            ;;
          "")
            ENABLE_GE="on"
            ENABLE_GE_COMMON="on"
            ENABLE_RT="on"
            ENABLE_PYTHON="on"
            ENABLE_PARSER="on"
            ENABLE_DFLOW="on"
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_TEFUSION="on"
            ENABLE_DVPP="on"
            ENABLE_AICPU="on"
            ENABLE_FFTS="on"
            ENABLE_RTS="on"
            ENABLE_HCCE="on"
            shift 2
            ;;
          "ge")
            ENABLE_GE_COMMON="on"
            ENABLE_RT="on"
            ENABLE_PYTHON="on"
            ENABLE_GE="on"
            ENABLE_PARSER="on"
            ENABLE_DFLOW="on"
            shift 2
            ;;
          "ge_common")
            ENABLE_GE_COMMON="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "rt")
            ENABLE_RT="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "python")
            ENABLE_PYTHON="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "parser")
            ENABLE_PARSER="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "dflow")
            ENABLE_DFLOW="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "engines")
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_TEFUSION="on"
            ENABLE_DVPP="on"
            ENABLE_AICPU="on"
            ENABLE_FFTS="on"
            ENABLE_RTS="on"
            ENABLE_HCCE="on"
            shift 2
            ;;
          "fe")
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "tefusion")
            ENABLE_ENGINES="on"
            ENABLE_TEFUSION="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "")
            ENABLE_GE="on"
            ENABLE_GE_COMMON="on"
            ENABLE_RT="on"
            ENABLE_PYTHON="on"
            ENABLE_PARSER="on"
            ENABLE_DFLOW="on"
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_DVPP="on"
            ENABLE_AICPU="on"
            ENABLE_FFTS="on"
            ENABLE_RTS="on"
            ENABLE_HCCE="on"
            shift 2
            ;;
          "ge")
            ENABLE_GE_COMMON="on"
            ENABLE_RT="on"
            ENABLE_PYTHON="on"
            ENABLE_GE="on"
            ENABLE_PARSER="on"
            ENABLE_DFLOW="on"
            shift 2
            ;;
          "ge_common")
            ENABLE_GE_COMMON="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "rt")
            ENABLE_RT="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "python")
            ENABLE_PYTHON="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "parser")
            ENABLE_PARSER="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "dflow")
            ENABLE_DFLOW="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "engines")
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_DVPP="on"
            ENABLE_AICPU="on"
            ENABLE_FFTS="on"
            ENABLE_RTS="on"
            ENABLE_HCCE="on"
            shift 2
            ;;
          "fe")
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "dvpp")
            ENABLE_ENGINES="on"
            ENABLE_DVPP="on"
            shift 2
            ;;
          "aicpu")
            ENABLE_ENGINES="on"
            ENABLE_AICPU="on"
            shift 2
            ;;
          "ffts")
            ENABLE_ENGINES="on"
            ENABLE_FFTS="on"
            shift 2
            ;;
          "hcce")
            ENABLE_ENGINES="on"
            ENABLE_HCCE="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "engine")
            # 把 fe、tefusion、hcce 和 acl 的 UT 合并在一个任务里执行
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_TEFUSION="on"
            if [ -n "${GIT_TARGET_BRANCH}" ] && [ "${GIT_TARGET_BRANCH}" != "master" ] && \
                [ "${GIT_TARGET_BRANCH}" != "develop" ]; then
              # hcce 的 UT 原来只在 master、develop 分支执行，合并后保持一致
              echo "Skip hcce test execution for engine on non-master branch"
            else
              ENABLE_HCCE="on"
            fi
            ENABLE_ACL_UT="on"
            # 不在这里设置 BUILD_METADEF，保持 build_acl 与 --ut=acl 的构建配置一致；
            # 后面的 engines 模块执行时会自行把它设为 on
            shift 2
            ;;
          "executor_c")
            ENABLE_GE_C="on"
            shift 2
            ;;
          "rts")
            ENABLE_ENGINES="on"
            ENABLE_RTS="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "autofuse")
            ENABLE_GE_AUTOFUSE="on"
            shift 2
            ;;
          "autofuse_framework")
            ENABLE_GE_AUTOFUSE_FRAMEWORK="on"
            shift 2
            ;;
          "autofuse_ascendc_api")
            ENABLE_GE_AUTOFUSE_ASCENDC_API="on"
            shift 2
            ;;
          *)
            usage
            exit 1
        esac
        ;;
      -s | --st)
        check_on "$ENABLE_ST" "$ENABLE_UT" "$ENABLE_GE" "$ENABLE_ENGINES" "$2"
        ENABLE_ST="on"
        case "$2" in
          "")
            ENABLE_GE="on"
            ENABLE_GE_COMMON="on"
            ENABLE_GE_COMMON_ATC="on"
            ENABLE_RT="on"
            ENABLE_HETERO="on"
            ENABLE_PYTHON="on"
            ENABLE_PARSER="on"
            ENABLE_DFLOW="on"
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_TEFUSION="on"
            ENABLE_DVPP="on"
            ENABLE_AICPU="on"
            ENABLE_FFTS="on"
            ENABLE_RTS="on"
            ENABLE_HCCE="on"
            shift 2
            ;;
          "ge")
            ENABLE_GE_COMMON="on"
            ENABLE_GE_COMMON_ATC="on"
            ENABLE_RT="on"
            ENABLE_HETERO="on"
            ENABLE_PYTHON="on"
            ENABLE_PARSER="on"
            ENABLE_DFLOW="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "ge_common")
            ENABLE_GE_COMMON="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "ge_common_atc")
            ENABLE_GE_COMMON_ATC="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "rt")
            ENABLE_RT="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "hetero")
            ENABLE_HETERO="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "python")
            ENABLE_PYTHON="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "parser")
            ENABLE_PARSER="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "dflow")
            ENABLE_DFLOW="on"
            ENABLE_GE="on"
            shift 2
            ;;
          "engines")
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_TEFUSION="on"
            ENABLE_DVPP="on"
            ENABLE_AICPU="on"
            ENABLE_FFTS="on"
            ENABLE_RTS="on"
            ENABLE_HCCE="on"
            shift 2
            ;;
          "fe")
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "tefusion")
            ENABLE_ENGINES="on"
            ENABLE_TEFUSION="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "dvpp")
            ENABLE_ENGINES="on"
            ENABLE_DVPP="on"
            shift 2
            ;;
          "aicpu")
            ENABLE_ENGINES="on"
            ENABLE_AICPU="on"
            shift 2
            ;;
          "ffts")
            ENABLE_ENGINES="on"
            ENABLE_FFTS="on"
            shift 2
            ;;
          "hcce")
            ENABLE_ENGINES="on"
            ENABLE_HCCE="on"
            BUILD_METADEF="on"
            shift 2
            ;;
          "engine")
            # 把 fe、tefusion、hcce 的 ST 合并在一个任务里执行
            ENABLE_ENGINES="on"
            ENABLE_FE="on"
            ENABLE_TEFUSION="on"
            if [ -n "${GIT_TARGET_BRANCH}" ] && [ "${GIT_TARGET_BRANCH}" != "master" ] && \
                [ "${GIT_TARGET_BRANCH}" != "develop" ]; then
              # hcce 的 ST 原来只在 master、develop 分支执行，合并后保持一致
              echo "Skip hcce test execution for engine on non-master branch"
            else
              ENABLE_HCCE="on"
            fi
            BUILD_METADEF="on"
            shift 2
            ;;
          "executor_c")
            ENABLE_GE_C="on"
            shift 2
            ;;
          "rts")
            ENABLE_ENGINES="on"
            ENABLE_RTS="on"
            shift 2
            ;;
          "autofuse")
            ENABLE_GE_AUTOFUSE="on"
            shift 2
            ;;
          "autofuse_framework")
            ENABLE_GE_AUTOFUSE_FRAMEWORK="on"
            shift 2
            ;;
          "autofuse_ascendc_api")
            ENABLE_GE_AUTOFUSE_ASCENDC_API="on"
            shift 2
            ;;
          "autofuse_e2e")
            ENABLE_GE_AUTOFUSE_E2E="on"
            shift 2
            ;;
          *)
            usage
            exit 1
        esac
        ;;
      --process_st)
        ENABLE_ST="on"
        ENABLE_ENGINES="on"
        ENABLE_FE="on"
        ENABLE_ST_WHOLE_PROCESS="on"
        BUILD_METADEF="on"
        shift 2
        ;;
      -c | --cov)
        COVERAGE="-c"
        shift
        ;;
      -h | --help)
        usage
        exit 0
        ;;
      -j)
        validate_positive_int "-j" "$2"
        THREAD_NUM="${PARSED_POSITIVE_INT}"
        shift 2
        ;;
      -v | --verbose)
        VERBOSE="-v"
        shift
        ;;
      --cann_3rd_lib_path)
        CANN_3RD_LIB_PATH="$(resolve_option_path "$1" "$2" "true" "true")" || exit 1
        shift 2
        ;;
      --asan)
        ASAN_VALUE=$(echo "$2" | tr '[:upper:]' '[:lower:]')
        if [ "$ASAN_VALUE" = "true" ] || [ "$ASAN_VALUE" = "on" ] || [ "$ASAN_VALUE" = "1" ]; then
          ASAN_MODE="true"
        elif [ "$ASAN_VALUE" = "false" ] || [ "$ASAN_VALUE" = "off" ] || [ "$ASAN_VALUE" = "0" ]; then
          ASAN_MODE="false"
        else
          echo "Error: Invalid --asan value: $2. Must be true or false."
          usage
          exit 1
        fi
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

  if [ -z "$ASAN_MODE" ]; then
    ARCH=$(uname -m)
    if [ "X$ARCH" != "Xaarch64" ]; then
      ASAN_MODE="true"
      echo "[INFO] ASAN auto-enabled on x86 architecture (${ARCH})"
    else
      echo ""
      echo "=========================================="
      echo "[WARNING] ARM architecture detected (aarch64)"
      echo "  Enabling ASAN on ARM may cause significant performance degradation"
      echo "  (execution time increase: 3x-18x compared to normal)"
      echo "=========================================="
      echo ""
      echo "Do you want to enable ASAN? [yes/no]"
      echo "(Auto-select 'no' in 5 seconds if no response)"
      echo ""

      read -t 5 -r ASAN_RESPONSE || ASAN_RESPONSE="no"
      ASAN_RESPONSE=$(echo "$ASAN_RESPONSE" | tr '[:upper:]' '[:lower:]')

      if [ "$ASAN_RESPONSE" = "yes" ] || [ "$ASAN_RESPONSE" = "y" ]; then
        ASAN_MODE="true"
        echo "[INFO] User selected: ASAN enabled"
      else
        ASAN_MODE="false"
        echo "[INFO] User selected (or auto): ASAN disabled"
      fi
      echo ""
    fi
  fi
  export ASAN_MODE=${ASAN_MODE}
  echo "[INFO] Final ASAN setting: ${ASAN_MODE}"

  if [ -n "$ASCEND_HOME_PATH" ]; then
    ASCEND_INSTALL_PATH="$ASCEND_HOME_PATH"
  else
    echo "Error: No environment variable 'ASCEND_HOME_PATH' was found, please check the cann environment configuration."
    exit 1
  fi
}

# check if changed files only include docs/, examples/ or README.md
# usage: check_changed_files "file1 file2 file3"
check_changed_files() {
  local changed_files="$1"
  local skip_build=true

  # if no changed files provided, return false (don't skip build)
  if [ -z "$changed_files" ]; then
    return 1
  fi

  # check each changed file
  for file in $changed_files; do
    # remove leading/trailing spaces and quotes
    file=$(echo "$file" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//;s/^"//;s/"$//')

    # check if file is README.md (case insensitive)
    if echo "$file" | grep -qi "^README\.md$"; then
      continue
    fi

    # check if file is CONTRIBUTING.md (case insensitive)
    if echo "$file" | grep -qi "^CONTRIBUTING\.md$"; then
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

    # check if file is AGENTS.md (case insensitive)
    if echo "$file" | grep -qi "^AGENTS\.md$"; then
      continue
    fi

    # if any file doesn't match the above patterns, don't skip build
    skip_build=false
    break
  done

  if [ "$skip_build" = true ]; then
    echo "[INFO] Changed files only contain docs/, examples/, .gitcode/, .claude/, .opencode/, README.md, CONTRIBUTING.md or AGENTS.md, skipping test."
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

build_acl() {
  echo "create build directory and build acl ut";
  mk_dir "${BUILD_PATH}"
  cd "${BUILD_PATH}"

  ENABLE_ACL_COV="$(echo ${ENABLE_ACL_COV} | tr 'a-z' 'A-Z')"
  ENABLE_ACL_UT="$(echo ${ENABLE_ACL_UT} | tr 'a-z' 'A-Z')"
  ENABLE_C_COV="$(echo ${ENABLE_C_COV} | tr 'a-z' 'A-Z')"
  ENABLE_C_UT="$(echo ${ENABLE_C_UT} | tr 'a-z' 'A-Z')"
  CMAKE_ARGS="-DBUILD_OPEN_PROJECT=True \
              -DENABLE_OPEN_SRC=True \
              -DASCENDCL_C=${ASCENDCL_C} \
              -DBUILD_METADEF=${BUILD_METADEF} \
              -DCMAKE_BUILD_TYPE=${CMAKE_BUILD_TYPE} \
              -DCMAKE_INSTALL_PREFIX=${OUTPUT_PATH} \
              -DASCEND_INSTALL_PATH=${ASCEND_INSTALL_PATH} \
              -DCANN_3RD_LIB_PATH=${CANN_3RD_LIB_PATH} \
              -DENABLE_TEST=True \
              -DENABLE_ACL_COV=${ENABLE_ACL_COV} \
              -DENABLE_ACL_UT=${ENABLE_ACL_UT} \
              -DENABLE_C_COV=${ENABLE_C_COV} \
              -DENABLE_C_UT=${ENABLE_C_UT} \
              -DPLATFORM=${PLATFORM} \
              -DPRODUCT=${PRODUCT}"

  echo "CMAKE_ARGS=${CMAKE_ARGS}"
  cmake ${CMAKE_ARGS} ..
  if [ $? -ne 0 ]; then
    echo "execute command: cmake ${CMAKE_ARGS} .. failed."
    return 1
  fi

  make ${VERBOSE} acl_utest -j${THREAD_NUM}
  if [ $? -ne 0 ]; then
    echo "execute command: make ${VERBOSE} -j${THREAD_NUM} failed."
    return 1
  fi
  echo "acl ut build success!"
}


run_ut_acl() {
  cp ${BUILD_PATH}/tests/acl_ut/ut/acl/acl_utest ${OUTPUT_PATH}

  local report_dir="${OUTPUT_PATH}/report/ut" && mk_dir "${report_dir}"
  export LD_PRELOAD=${USE_ASAN}
  export ASAN_OPTIONS=detect_odr_violation=0
  RUN_TEST_CASE="${OUTPUT_PATH}/acl_utest --gtest_output=xml:${report_dir}/acl_utest.xml" && ${RUN_TEST_CASE}
  if [[ "$?" -ne 0 ]]; then
    echo "!!! UT FAILED, PLEASE CHECK YOUR CHANGES !!!"
    echo -e "\033[31m${RUN_TEST_CASE}\033[0m"
    exit 1;
  fi
  unset LD_PRELOAD
  unset ASAN_OPTIONS
  echo "Generated coverage statistics, please wait..."
  cd ${BASEPATH}
  rm -rf ${BASEPATH}/cov
  mkdir ${BASEPATH}/cov
  source ${BASEPATH}/scripts/support_multiple_versions_of_lcov.sh

  # Use version-appropriate lcov parameters
  local lcov_params=""
  local lcov_remove_params=""
  local lcov_parallel_params=""
  local lcov_parallel_ignore=""
  local lcov_rc_param=""

  if [ "$(get_lcov_major_version)" -ge 2 ] 2>/dev/null; then
    lcov_params="--ignore-errors mismatch,unused,negative --rc geninfo_unexecuted_blocks=1"
    lcov_remove_params="--ignore-errors mismatch,unused,negative"
    lcov_parallel_ignore=$(get_lcov_parallel_ignore_errors)
    lcov_rc_param=$(get_lcov_unexecuted_blocks_param)
    genhtml_ignore_errors=$(get_genhtml_ignore_errors)
  fi

  # 获取 lcov 并行参数（仅在 >= 2.3 时生效）
  lcov_parallel_params=$(get_lcov_parallel_params 4)

  lcov -c -d ${BUILD_RELATIVE_PATH}/tests/acl_ut/ut/acl \
       ${lcov_params} ${lcov_parallel_params} ${lcov_parallel_ignore} ${lcov_rc_param} \
       -o cov/tmp.info
  lcov -r cov/tmp.info '*/output/*' "*/${BUILD_RELATIVE_PATH}/opensrc/*" "*/${BUILD_RELATIVE_PATH}/proto/*" \
      '*/third_party/*' '*/tests/*' '/usr/local/*' '/usr/include/*' \
      "${ASCEND_INSTALL_PATH}/*" "${CANN_3RD_LIB_PATH}/*" \
      ${lcov_remove_params} ${lcov_parallel_params} ${lcov_parallel_ignore} ${lcov_rc_param} \
      -o cov/coverage.info
  cd ${BASEPATH}/cov
  genhtml coverage.info -o cov/html ${genhtml_ignore_errors}
}

main() {
  cd "${BASEPATH}"
  checkopts "$@"

  # check if changed files only contain docs/, examples/ or README.md
  if [ -n "$CHANGED_FILES" ]; then
    if check_changed_files "$CHANGED_FILES"; then
      exit 200
    fi
  fi

  # 为当前 run_test.sh 进程创建唯一的汇总文件名
  TEST_SUMMARY_FILE="${OUTPUT_PATH}/.test_summary_$$.tmp"
  export TEST_SUMMARY_FILE

  # build acl ut
  if [ "X$ENABLE_ACL_UT" = "Xon" ]; then
    echo "---------------- acl ut build start ----------------"
    g++ -v
    mk_dir ${OUTPUT_PATH}
    build_acl
    if [[ "$?" -ne 0 ]]; then
      echo "acl ut build failed.";
      exit 1;
    fi
    echo "---------------- acl ut build finished ----------------"

    rm -f ${OUTPUT_PATH}/libgmock*.so
    rm -f ${OUTPUT_PATH}/libgtest*.so
    rm -f ${OUTPUT_PATH}/lib*_stub.so

    chmod -R 750 ${OUTPUT_PATH}

    echo "---------------- acl ut output generated ----------------"
    run_ut_acl
    # run_ut_acl 结束时当前目录已被切走，后续模块用相对路径调用构建脚本，这里切回代码根目录
    cd "${BASEPATH}"
    # 覆盖率报告按模块名取文件，这里按模块名单独留一份（只在带 -c 统计覆盖率时执行）
    if [ -n "${COVERAGE}" ] && [ -f "${BASEPATH}/cov/coverage.info" ]; then
      cp "${BASEPATH}/cov/coverage.info" "${BASEPATH}/coverage_ut_acl.info"
    fi
    # acl 的 UT 已并入 engine 任务：还有其它模块需要执行时，不在这里结束
    if [ "X$ENABLE_ENGINES" != "Xon" ]; then
      exit 0
    fi
  fi

  if [ "X$ENABLE_UT" != "Xon" ] && [ "X$ENABLE_ST" != "Xon" ]; then
    ENABLE_UT="on"
    ENABLE_ST="on"
    ENABLE_GE="on"
    ENABLE_GE_COMMON="on"
    ENABLE_RT="on"
    ENABLE_HETERO="on"
    ENABLE_PYTHON="on"
    ENABLE_PARSER="on"
    ENABLE_DFLOW="on"
    ENABLE_ENGINES="on"
    ENABLE_FE="on"
    ENABLE_TEFUSION="on"
    ENABLE_DVPP="on"
    ENABLE_AICPU="on"
    ENABLE_FFTS="on"
    ENABLE_RTS="on"
    ENABLE_HCCE="on"
  fi

  export BUILD_METADEF=${BUILD_METADEF}
  export ASCEND_INSTALL_PATH=${ASCEND_INSTALL_PATH}
  export CANN_3RD_LIB_PATH=${CANN_3RD_LIB_PATH}

  if [ ! -f ${ASCEND_INSTALL_PATH}/fwkacllib/lib64/switch_by_index.o ]; then
    mkdir -p ${ASCEND_INSTALL_PATH}/fwkacllib/lib64/
    touch ${ASCEND_INSTALL_PATH}/fwkacllib/lib64/switch_by_index.o
  fi

  # module ge
  if [ "X$ENABLE_GE" = "Xon" ]; then
    # ge ut
    if [ "X$ENABLE_UT" == "Xon" ]; then
      if [ "X$ENABLE_GE_COMMON" = "Xon" ] && [ "X$ENABLE_RT" = "Xon" ] && [ "X$ENABLE_PYTHON" = "Xon" ] && [ "X$ENABLE_PARSER" = "Xon" ] && [ "X$ENABLE_DFLOW" = "Xon" ]; then
        bash scripts/build_fwk.sh -t -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_GE_COMMON" = "Xon" ]; then
        bash scripts/build_fwk.sh -T -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_RT" = "Xon" ]; then
        bash scripts/build_fwk.sh -L -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_PYTHON" = "Xon" ]; then
        bash scripts/build_fwk.sh -l -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_PARSER" = "Xon" ]; then
        bash scripts/build_fwk.sh -m -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_DFLOW" = "Xon" ]; then
        bash scripts/build_fwk.sh -o -j $THREAD_NUM $VERBOSE $COVERAGE
      else
        echo "unknown ut type."
      fi
    fi

    # ge st
    if [ "X$ENABLE_ST" = "Xon" ]; then
      if [ "X$ENABLE_GE_COMMON" = "Xon" ] && [ "X$ENABLE_RT" = "Xon" ] && [ "X$ENABLE_HETERO" = "Xon" ] && [ "X$ENABLE_PYTHON" == "Xon" ] && [ "X$ENABLE_PARSER" == "Xon" ] && [ "X$ENABLE_DFLOW" == "Xon" ]; then
        bash scripts/build_fwk.sh -s -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_GE_COMMON" = "Xon" ]; then
        bash scripts/build_fwk.sh -O -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_GE_COMMON_ATC" = "Xon" ]; then
        bash scripts/build_fwk.sh -G -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_RT" = "Xon" ]; then
        bash scripts/build_fwk.sh -R -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_HETERO" = "Xon" ]; then
        bash scripts/build_fwk.sh -K -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_PYTHON" = "Xon" ]; then
        bash scripts/build_fwk.sh -P -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_PARSER" = "Xon" ]; then
        bash scripts/build_fwk.sh -n -j $THREAD_NUM $VERBOSE $COVERAGE
      elif [ "X$ENABLE_DFLOW" = "Xon" ]; then
        bash scripts/build_fwk.sh -D -j $THREAD_NUM $VERBOSE $COVERAGE
      else
        echo "unknown type st."
      fi
    fi
  fi

  # module fe
  if [ "X$ENABLE_ENGINES" = "Xon" ]; then
    local build_metadef_backup="${BUILD_METADEF}"
    BUILD_METADEF="on"
    # engines ut
    if [ "X$ENABLE_UT" == "Xon" ]; then
      if [ "X$ENABLE_FE" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -u -n -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_TEFUSION" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -u -t -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_DVPP" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -k -u -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_AICPU" = "Xon"  ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -a -u -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_FFTS" = "Xon" ]; then
        bash scripts/build.sh -f -u -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_RTS" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -u -r -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_HCCE" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -u -e -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
    fi

    # engines st
    if [ "X$ENABLE_ST" = "Xon" ]; then
      if [ "X$ENABLE_FE" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -s -n -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_DVPP" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -k -s -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_AICPU" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -a -s -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_FFTS" = "Xon" ]; then
        bash scripts/build.sh -f -s -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_TEFUSION" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -s -t -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
      if [ "X$ENABLE_HCCE" = "Xon" ]; then
        export LD_LIBRARY_PATH=${ASCEND_INSTALL_PATH}/lib64:${ASCEND_INSTALL_PATH}/devlib:$LD_LIBRARY_PATH
        bash scripts/build.sh -s -e -j $THREAD_NUM $VERBOSE $COVERAGE
      fi

      # fe process st
      if [ "X$ENABLE_ST_WHOLE_PROCESS" = "Xon" ]; then
        bash scripts/build.sh -w -n -j $THREAD_NUM $VERBOSE $COVERAGE
      fi
    fi
    BUILD_METADEF="${build_metadef_backup}"
  fi

  # module executor_c
  if [ "X$ENABLE_GE_C" == "Xon" ]; then
    # executor_c ut
    if [ "X$ENABLE_UT" = "Xon" ]; then
      bash scripts/build_executor_c.sh -u -j $THREAD_NUM $VERBOSE $COVERAGE
    fi

    # executor_c st
    if [ "X$ENABLE_ST" = "Xon" ]; then
      bash scripts/build_executor_c.sh -s -j $THREAD_NUM $VERBOSE $COVERAGE
    fi
  fi

  # module autofuse
  if [ "X$ENABLE_GE_AUTOFUSE" == "Xon" ]; then
    # executor_c ut
    if [ "X$ENABLE_UT" = "Xon" ]; then
      bash scripts/test/run_autofuse_test.sh -u -j $THREAD_NUM $VERBOSE $COVERAGE
    fi

    # executor_c st
    if [ "X$ENABLE_ST" = "Xon" ]; then
      bash scripts/test/run_autofuse_test.sh -s -j $THREAD_NUM $VERBOSE $COVERAGE
    fi
  fi

  # module autofuse_framework
  if [ "X$ENABLE_GE_AUTOFUSE_FRAMEWORK" == "Xon" ]; then
    # autofuse_framework ut
    if [ "X$ENABLE_UT" = "Xon" ]; then
      bash scripts/test/run_autofuse_test.sh -u -m framework -j $THREAD_NUM $VERBOSE $COVERAGE
    fi
    # autofuse_framework st
    if [ "X$ENABLE_ST" = "Xon" ]; then
      bash scripts/test/run_autofuse_test.sh -s -m framework -j $THREAD_NUM $VERBOSE $COVERAGE
    fi
  fi

  # module autofuse_ascendc_api
  if [ "X$ENABLE_GE_AUTOFUSE_ASCENDC_API" == "Xon" ]; then
    # autofuse_ascendc_api ut
    if [ "X$ENABLE_UT" = "Xon" ]; then
      bash scripts/build_executor_c.sh -u -j $THREAD_NUM $VERBOSE $COVERAGE
    fi
    # autofuse_ascendc_api st
    if [ "X$ENABLE_ST" = "Xon" ]; then
      bash scripts/test/run_autofuse_test.sh -s -m framework -j $THREAD_NUM $VERBOSE $COVERAGE
    fi
  fi

  # module autofuse_e2e
  if [ "X$ENABLE_GE_AUTOFUSE_E2E" == "Xon" ]; then
    # autofuse_e2e st
    if [ "X$ENABLE_ST" = "Xon" ]; then
      bash scripts/build_executor_c.sh -s -j $THREAD_NUM $VERBOSE $COVERAGE
    fi
  fi

  # engine 类型把多个模块放在同一个任务里执行。覆盖率报告按模块名取 coverage_<ut|st>_<模块>.info，
  # 这里把各模块产生的覆盖率文件按模块名各留一份。
  if [ -n "${COVERAGE}" ] && [ "X$ENABLE_FE" = "Xon" ] && [ "X$ENABLE_TEFUSION" = "Xon" ]; then
    for cov_kind in ut st; do
      if [ "X${cov_kind}" = "Xut" ] && [ "X$ENABLE_UT" != "Xon" ]; then
        continue
      fi
      if [ "X${cov_kind}" = "Xst" ] && [ "X$ENABLE_ST" != "Xon" ]; then
        continue
      fi
      for cov_module in fe tefusion hcce; do
        if [ -f "${BASEPATH}/cov_${cov_module}_${cov_kind}/coverage.info" ]; then
          cp "${BASEPATH}/cov_${cov_module}_${cov_kind}/coverage.info" "${BASEPATH}/coverage_${cov_kind}_${cov_module}.info"
        fi
      done
    done
  fi

  date +"test end: %Y-%m-%d %H:%M:%S"
}

main "$@"
