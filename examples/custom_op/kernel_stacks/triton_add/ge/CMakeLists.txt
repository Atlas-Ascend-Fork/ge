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
project(custom_op_sample)

set(ASCEND_PATH $ENV{ASCEND_HOME_PATH})

set(INCLUDE_DIR ${ASCEND_PATH}/include)

aux_source_directory(${PROJECT_SOURCE_DIR}/src SRC_LIST)

set(common_compile_options
        -std=c++17
        -Wall
)

set(common_compile_definitions
        _GLIBCXX_USE_CXX11_ABI=0
)
message(STATUS "ASCEND_PATH: ${ASCEND_PATH}")

############ libcust_opapi.so ############
add_library(${PROJECT_NAME} SHARED ${SRC_LIST})

# 固定.so名字
set_target_properties(${PROJECT_NAME} PROPERTIES
        OUTPUT_NAME cust_opapi
)
target_compile_options(${PROJECT_NAME} PRIVATE
        ${common_compile_options}
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
        ${common_compile_definitions}
)


target_include_directories(${PROJECT_NAME} PRIVATE
        ${INCLUDE_DIR}
        ${INCLUDE_DIR}/graph
        ${INCLUDE_DIR}/register
        ${INCLUDE_DIR}/external
)

target_link_options(${PROJECT_NAME} PRIVATE
)

target_link_directories(${PROJECT_NAME} PRIVATE
        ${ASCEND_PATH}/lib64/
)

target_link_libraries(${PROJECT_NAME} PRIVATE
        -Wl,--no-as-needed
        ascendcl
        lowering
        -Wl,--as-needed
)


############ GE Session 原生驱动 ############
# 直接构图 Data + Data -> AddCustom 并执行。
add_executable(triton_add_session_run
        session_run/main.cc
)
target_compile_options(triton_add_session_run PRIVATE ${common_compile_options})
target_compile_definitions(triton_add_session_run PRIVATE ${common_compile_definitions})
target_include_directories(triton_add_session_run PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${INCLUDE_DIR}
        ${INCLUDE_DIR}/graph
        ${INCLUDE_DIR}/ge
        ${INCLUDE_DIR}/external
        ${ASCEND_PATH}/opp/built-in/op_proto/inc
)
target_link_directories(triton_add_session_run PRIVATE ${ASCEND_PATH}/lib64/)
# 驱动直接链接算子交付件：Execute 中缓存的 npubin 句柄要等图卸载、会话销毁后才能卸载，
# 释放入口 ReleaseTritonAddKernelBinary 由交付件导出，驱动在 GEFinalize 前调用。
target_link_libraries(triton_add_session_run PRIVATE ${PROJECT_NAME} graph graph_base ge_runner)

set(CUSTOM_INSTALL_PATH ${CMAKE_SOURCE_DIR}/output)

# GE Session 按标准 OPP 包布局加载算子实现库。
if(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    set(OPP_OS_TYPE "windows")
else()
    set(OPP_OS_TYPE "linux")
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" OPP_ARCH_LOWER)
if(OPP_ARCH_LOWER MATCHES "^(aarch64|arm64)$")
    set(OPP_CPU_TYPE "aarch64")
elseif(OPP_ARCH_LOWER MATCHES "^(x86_64|amd64)$")
    set(OPP_CPU_TYPE "x86_64")
else()
    set(OPP_CPU_TYPE "${OPP_ARCH_LOWER}")
endif()
set(OPP_LIB_DIR ${CUSTOM_INSTALL_PATH}/op_graph/lib/${OPP_OS_TYPE}/${OPP_CPU_TYPE})

# 交付件直接输出到 OPP 布局目录，不再 install 一份副本：驱动链接的与 GE 按 ASCEND_CUSTOM_OPP_PATH
# dlopen 的必须是同一个文件，否则进程内会出现两份注册了同名算子的 libcust_opapi.so。
file(MAKE_DIRECTORY "${OPP_LIB_DIR}")
set_target_properties(${PROJECT_NAME} PROPERTIES
        LIBRARY_OUTPUT_DIRECTORY ${OPP_LIB_DIR}
)
install(FILES src/add_custom.h DESTINATION ${CUSTOM_INSTALL_PATH}/op_graph/include)
install(
        TARGETS triton_add_session_run
        DESTINATION ${CUSTOM_INSTALL_PATH}
)
# 安装到 output/ 的驱动相对自身位置找交付件；构建树中的驱动由 CMake 自动写入构建期 rpath。
set_target_properties(triton_add_session_run PROPERTIES
        BUILD_RPATH ${OPP_LIB_DIR}
        INSTALL_RPATH "$ORIGIN/op_graph/lib/${OPP_OS_TYPE}/${OPP_CPU_TYPE}"
)

set(MY_PROJECT_NAME ${PROJECT_NAME})
set(MY_CUSTOM_INSTALL_PATH ${CUSTOM_INSTALL_PATH})

install(CODE "
    message(STATUS \"\")
    message(STATUS \"===================================================\")
    message(STATUS \"Installation of ${MY_PROJECT_NAME} completed!\")
    message(STATUS \"Generated files are:\")
    message(STATUS \"  ${OPP_LIB_DIR}/libcust_opapi.so\")
    message(STATUS \"  ${MY_CUSTOM_INSTALL_PATH}/triton_add_session_run\")
    message(STATUS \"Please set environment variables:\")
    message(STATUS \"  export ASCEND_CUSTOM_OPP_PATH=${MY_CUSTOM_INSTALL_PATH}:\$ASCEND_CUSTOM_OPP_PATH\")
")
