# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

# Create the OPP proto target passed to add_es_library for fusion pass samples.
#
# Legacy OPP layouts expose built-in prototypes through op_proto/lib/<os>/<arch>/libopsproto.so.
# Ascend950 and later only ship op_graph/lib/<os>/<arch>/libopgraph_*.so. In that case create a small
# wrapper shared library that pulls in the op_graph prototype modules. add_es_library copies this
# wrapper into a temporary op_proto/custom layout, so the existing gen_esb discovery keeps working.
function(add_fusion_pass_op_proto_target target_name ascend_path)
  execute_process(COMMAND uname -m OUTPUT_VARIABLE _opp_arch OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(_opp_arch STREQUAL "arm64")
    set(_opp_arch "aarch64")
  endif()

  set(_opgraph_dir "${ascend_path}/opp/built-in/op_graph/lib/linux/${_opp_arch}")
  set(_opproto_lib "${ascend_path}/opp/built-in/op_proto/lib/linux/${_opp_arch}/libopsproto.so")

  if(EXISTS "${_opgraph_dir}" AND NOT EXISTS "${_opproto_lib}")
    file(GLOB _opgraph_libs "${_opgraph_dir}/libopgraph_*.so")
    if(NOT _opgraph_libs)
      message(FATAL_ERROR "No libopgraph_*.so found in ${_opgraph_dir}")
    endif()
    set(_stub_file "${CMAKE_CURRENT_BINARY_DIR}/${target_name}_stub.cc")
    file(WRITE "${_stub_file}" "// Auto-generated stub for the OPP op_graph prototype libraries.\n")
    add_library(${target_name} SHARED "${_stub_file}")
    target_link_options(${target_name} PRIVATE -Wl,--no-as-needed)
    target_link_libraries(${target_name} PRIVATE ${_opgraph_libs})
    set_target_properties(${target_name} PROPERTIES
        BUILD_RPATH "${_opgraph_dir}")
  else()
    add_library(${target_name} INTERFACE)
    set_target_properties(${target_name} PROPERTIES
        INTERFACE_LIBRARY_OUTPUT_DIRECTORY "${ascend_path}/opp/built-in/op_proto")
  endif()
endfunction()
