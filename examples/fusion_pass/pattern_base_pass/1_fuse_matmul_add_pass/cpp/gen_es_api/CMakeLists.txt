# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
message(STATUS "ASCEND_PATH: ${ASCEND_PATH}")
message(STATUS "PROJECT_SOURCE_DIR: ${PROJECT_SOURCE_DIR}")

###########  generate eager style api using generate_es_package.cmake  ######################
set(CMAKE_CURRENT_BINARY_DIR ${PROJECT_SOURCE_DIR}/build)

message(STATUS "Binary directory: ${CMAKE_CURRENT_BINARY_DIR}")

# 设置输出路径
set(ES_OUTPUT_PATH ${CMAKE_CURRENT_BINARY_DIR}/es_output)
message(STATUS "ES_OUTPUT_PATH: ${ES_OUTPUT_PATH}")

# 尝试使用 find_package 方式（适用于 run 包环境）
# 如果 run 包中有 generate_es_package.cmake，优先使用
if (EXISTS "${ASCEND_PATH}/include/ge/cmake/generate_es_package.cmake")
    list(APPEND CMAKE_MODULE_PATH "${ASCEND_PATH}/include/ge/cmake")
    find_package(GenerateEsPackage REQUIRED)
    message(STATUS "Using GenerateEsPackage from run package")
else ()
    message(FATAL_ERROR "Cannot find generate_es_package.cmake. Please ensure:\n"
            "  1. Run package is installed and ASCEND_PATH is set correctly, or\n"
            "  2. Source code contains generate_es_package.cmake")
endif ()

include_directories(
        ${ASCEND_PATH}/include
        ${ASCEND_PATH}/include/graph/
)

#生成算子 ES API
include("${CMAKE_CURRENT_LIST_DIR}/../../../../cmake/fusion_pass_op_proto.cmake")
add_fusion_pass_op_proto_target(opgraph_all "${ASCEND_PATH}")
add_es_library_and_whl(
        ES_LINKABLE_AND_ALL_TARGET es_all
        OPP_PROTO_TARGET opgraph_all
        OUTPUT_PATH ${ES_OUTPUT_PATH}
)
