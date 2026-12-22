# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

# asc_op_compile: tbe fusion adapter (libasc_op_compile.so), loaded at runtime
# when the installed opp package does NOT contain built-in/op_impl/ai_core/tbe/impl/ops_legacy.
add_library(asc_op_compile_headers INTERFACE)
target_include_directories(asc_op_compile_headers INTERFACE
    $<BUILD_INTERFACE:${AIR_CODE_DIR}/compiler/asc_op_compile/inc>
    $<BUILD_INTERFACE:${AIR_CODE_DIR}/compiler/asc_op_compile/inc/tensor_engine>
)

file(GLOB ASC_OP_COMPILE_SRC_CPP RELATIVE ${CMAKE_CURRENT_LIST_DIR}
     "common/*.cc"
     "cache/*.cc"
     "binary/*.cc"
     "compile/*.cc"
     "file_handle/*.cc"
     "dfxinfo_manager/*.cc"
     "assemble_json/*.cc"
     "python_adapter/*.cc"
     "api/*.cc"
    )

add_library(asc_op_compile SHARED
    ${ASC_OP_COMPILE_SRC_CPP}
    )

target_include_directories(asc_op_compile PRIVATE
  ${HI_PYTHON_INC}
  ${CMAKE_CURRENT_LIST_DIR}
  ${AIR_CODE_DIR}/compiler/asc_op_compile/inc
  ${AIR_CODE_DIR}/compiler/asc_op_compile/inc/tensor_engine
  ${AIR_CODE_DIR}/compiler/engines/nn_engine/utils/
  ${AIR_CODE_DIR}/compiler/engines/nn_engine/inc/
  )

target_compile_options(asc_op_compile PRIVATE
  -fno-strict-aliasing
  )

target_compile_definitions(asc_op_compile PRIVATE
      google=ascend_private
    )

target_link_libraries(asc_op_compile
    PRIVATE
        ge_intf_pub
        ge_metadef_headers
        msprof_headers
        runtime_headers
        graph
        register
        static_mmpa
        unified_dlog
        c_sec
        json
        error_manager
        atrace_share
        aicore_utils
    PUBLIC
        asc_op_compile_headers
)

if (BUILD_OPEN_PROJECT OR ENABLE_OPEN_SRC)
    install(TARGETS asc_op_compile ${INSTALL_OPTIONAL}
            LIBRARY DESTINATION ${INSTALL_LIBRARY_DIR}
            )
endif()
