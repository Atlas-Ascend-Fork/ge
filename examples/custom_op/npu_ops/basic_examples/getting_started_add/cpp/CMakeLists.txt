# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.

cmake_minimum_required(VERSION 3.16)
find_package(ASC REQUIRED)
project(getting_started_add LANGUAGES ASC CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(ASCEND_HOME_PATH "$ENV{ASCEND_HOME_PATH}")
if(NOT IS_DIRECTORY "${ASCEND_HOME_PATH}/include")
  message(FATAL_ERROR "Source the CANN Toolkit set_env.sh before configuring this sample.")
endif()
set(ASCENDC_NPU_ARCH "dav-2201" CACHE STRING "Ascend C compiler architecture")
get_filename_component(REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../.." ABSOLUTE)

string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" OPP_ARCH)
if(OPP_ARCH MATCHES "^(aarch64|arm64)$")
  set(OPP_ARCH "aarch64")
elseif(OPP_ARCH MATCHES "^(x86_64|amd64)$")
  set(OPP_ARCH "x86_64")
endif()

add_library(getting_started_add_op SHARED ge/custom_op.cpp ../kernel/add.asc)
target_compile_definitions(getting_started_add_op PRIVATE _GLIBCXX_USE_CXX11_ABI=0)
target_compile_options(getting_started_add_op PRIVATE $<$<COMPILE_LANGUAGE:ASC>:--npu-arch=${ASCENDC_NPU_ARCH}>)
target_include_directories(getting_started_add_op PRIVATE
  "${REPO_ROOT}/inc/graph_metadef/external"
  "${ASCEND_HOME_PATH}/include"
  "${ASCEND_HOME_PATH}/include/graph"
  "${ASCEND_HOME_PATH}/include/register"
  "${ASCEND_HOME_PATH}/include/external"
)
target_link_directories(getting_started_add_op PRIVATE "${ASCEND_HOME_PATH}/lib64")
target_link_libraries(getting_started_add_op PRIVATE
  -Wl,--no-as-needed ascendcl ascendc_runtime lowering register gert dl -Wl,--as-needed
)

add_executable(getting_started_add_session_run session_run/main.cc)
target_compile_definitions(getting_started_add_session_run PRIVATE _GLIBCXX_USE_CXX11_ABI=0)
target_include_directories(getting_started_add_session_run PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/ge"
  "${ASCEND_HOME_PATH}/include"
  "${ASCEND_HOME_PATH}/include/graph"
  "${ASCEND_HOME_PATH}/include/ge"
  "${ASCEND_HOME_PATH}/opp/built-in/op_proto/inc"
)
target_link_directories(getting_started_add_session_run PRIVATE "${ASCEND_HOME_PATH}/lib64")
target_link_libraries(getting_started_add_session_run PRIVATE graph ge_runner ge_compiler ascendcl graph_base)

install(TARGETS getting_started_add_op LIBRARY DESTINATION "op_graph/lib/linux/${OPP_ARCH}")
install(FILES ge/getting_started_add.h DESTINATION op_graph/include)
