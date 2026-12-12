# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -fprofile-arcs -ftest-coverage")
set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -fprofile-arcs -ftest-coverage")
add_subdirectory(autofuse)
add_subdirectory(common)

add_executable(test_main test_main.cpp)

set(PEM_DAVINCI_PATH "${ASCEND_INSTALL_PATH}/x86_64-linux/simulator/dav_2201/lib/libpem_davinci.so")
if(EXISTS "${PEM_DAVINCI_PATH}")
    target_link_libraries(test_main PRIVATE ${PEM_DAVINCI_PATH})
endif()

target_link_libraries(test_main PRIVATE
    atrace
    error_manager
    aihac_symbolizer
    runtime
    metadef
    GTestShared::gtest
)
if(TARGET ascir_ops_headers)
    add_dependencies(test_main ascir_ops_headers)
endif()
gtest_discover_tests(test_main)
