# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

cmake_minimum_required(VERSION 3.16)
find_package(ASC REQUIRED)
project(python_attached_stream_add LANGUAGES ASC CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(ASCEND_HOME_PATH "$ENV{ASCEND_HOME_PATH}")
if(NOT ASCEND_HOME_PATH)
  message(FATAL_ERROR "ASCEND_HOME_PATH is empty. Please source CANN set_env.sh first.")
endif()
set(ASCENDC_NPU_ARCH "dav-2201" CACHE STRING "Ascend C compiler architecture")

set(ES_OUTPUT_PATH "${CMAKE_BINARY_DIR}/es_output")
set(OPP_OUTPUT_PATH "${CMAKE_CURRENT_SOURCE_DIR}/output")
set(LAUNCHER_OUTPUT_PATH "${CMAKE_BINARY_DIR}/launcher")

add_compile_definitions(_GLIBCXX_USE_CXX11_ABI=0 google=ascend_private)

if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
  set(OPP_OS_TYPE "windows")
else()
  set(OPP_OS_TYPE "linux")
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" PROCESSOR_LOWER)
if(PROCESSOR_LOWER MATCHES "^(aarch64|arm64)$")
  set(OPP_CPU_TYPE "aarch64")
elseif(PROCESSOR_LOWER MATCHES "^(x86_64|amd64)$")
  set(OPP_CPU_TYPE "x86_64")
else()
  set(OPP_CPU_TYPE "${PROCESSOR_LOWER}")
endif()
set(OPP_PROTO_OUTPUT_PATH "${OPP_OUTPUT_PATH}/op_proto/custom")
set(CUSTOM_OP_OUTPUT_PATH "${OPP_OUTPUT_PATH}/op_graph/lib/${OPP_OS_TYPE}/${OPP_CPU_TYPE}")

# 1) OPP 原型库（libcust_opapi.so）：只承载 REG_OP 原型，供 GE 装载和 gen_esb 生成 ES API。
#    运行期的 infer_meta 与 execute 实现由 src/ge/attached_stream_add.py 的 Python 装饰器注册。
add_library(python_attached_stream_add_op_proto SHARED proto/add_custom.cc)
target_compile_definitions(python_attached_stream_add_op_proto PRIVATE OP_PROTO_LIB)
target_compile_options(python_attached_stream_add_op_proto PRIVATE -fvisibility=hidden)
target_include_directories(python_attached_stream_add_op_proto PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/proto"
  "${ASCEND_HOME_PATH}/include"
  "${ASCEND_HOME_PATH}/include/external"
)
target_link_libraries(python_attached_stream_add_op_proto PRIVATE
  "${ASCEND_HOME_PATH}/lib64/libopp_registry.so"
  "${ASCEND_HOME_PATH}/lib64/libgraph.so"
  "${ASCEND_HOME_PATH}/lib64/libgraph_base.so"
)
set_target_properties(python_attached_stream_add_op_proto PROPERTIES
  OUTPUT_NAME cust_opapi
  LIBRARY_OUTPUT_DIRECTORY "${OPP_PROTO_OUTPUT_PATH}"
  RUNTIME_OUTPUT_DIRECTORY "${OPP_PROTO_OUTPUT_PATH}"
  ARCHIVE_OUTPUT_DIRECTORY "${OPP_PROTO_OUTPUT_PATH}"
)
add_custom_command(TARGET python_attached_stream_add_op_proto POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CUSTOM_OP_OUTPUT_PATH}"
  COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:python_attached_stream_add_op_proto>" "${CUSTOM_OP_OUTPUT_PATH}"
)

# 2) ES Python 构图 wrapper：由 gen_esb 从 OPP 原型库生成 es_custom 包。
list(APPEND CMAKE_MODULE_PATH "${ASCEND_HOME_PATH}/include/ge/cmake")
find_package(GenerateEsPackage REQUIRED)
add_es_library(
  ES_LINKABLE_AND_ALL_TARGET es_custom
  OPP_PROTO_TARGET python_attached_stream_add_op_proto
  OUTPUT_PATH ${ES_OUTPUT_PATH}
)

# 3) 预编译 Add kernel 的 launcher：与入门样例共用 ../../../basic_examples/getting_started_add/kernel/add.asc，
#    导出 C 接口 LaunchGettingStartedAdd(x, y, z, stream)，execute 回调经 ctypes 按同名符号调用，
#    把 stream 参数换成辅流即在辅流上下发。
add_library(python_attached_stream_add_launcher SHARED ${CMAKE_CURRENT_SOURCE_DIR}/../../../basic_examples/getting_started_add/kernel/add.asc)
target_compile_options(python_attached_stream_add_launcher PRIVATE
  $<$<COMPILE_LANGUAGE:ASC>:--npu-arch=${ASCENDC_NPU_ARCH}>
)
target_include_directories(python_attached_stream_add_launcher PRIVATE
  "${ASCEND_HOME_PATH}/include"
  "${ASCEND_HOME_PATH}/include/graph"
  "${ASCEND_HOME_PATH}/include/register"
  "${ASCEND_HOME_PATH}/include/external"
)
target_link_directories(python_attached_stream_add_launcher PRIVATE "${ASCEND_HOME_PATH}/lib64")
target_link_libraries(python_attached_stream_add_launcher PRIVATE
  -Wl,--no-as-needed ascendcl ascendc_runtime dl -Wl,--as-needed
)
set_target_properties(python_attached_stream_add_launcher PROPERTIES
  OUTPUT_NAME "python_attached_stream_add_launcher"
  LIBRARY_OUTPUT_DIRECTORY "${LAUNCHER_OUTPUT_PATH}"
)
