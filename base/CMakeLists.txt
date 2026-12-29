# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

include(../cmake/function.cmake)
add_subdirectory(slice)
add_subdirectory(common/om2/model_data)

##################################################################
# python_custom_op.proto 只有 base 使用（PYTHON_CUSTOM_OPS 分区的序列化格式），由使用方自己生成并编译：
# 它不能挂在 graph_metadef 的 metadef_protos 上——产品构建既不设 BUILD_METADEF，也不设 ENABLE_TEST，
# graph_metadef 整个不参与配置，那份 .pb.h 没有生成者、.pb.cc 也没有编译者。
set(PYTHON_CUSTOM_OP_PROTO_LIST
    "${METADEF_PROTO_DIR}/python_custom_op.proto"
)
generate_cann_protobuf(python_custom_op_protos PYTHON_CUSTOM_OP_PROTO_SRCS PYTHON_CUSTOM_OP_PROTO_HDRS
    ${PYTHON_CUSTOM_OP_PROTO_LIST} "--proto_path=${METADEF_PROTO_DIR}" TARGET)
set(PYTHON_CUSTOM_OP_PROTO_INCLUDE_DIR "${CMAKE_BINARY_DIR}/proto/python_custom_op_protos")

##################################################################
set(SRC_FORMAT_TRANSFERS
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_c1hwncoc0_hwcn.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_dhwcn_fractal_z_3D.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_dhwnc_fractal_z_3D_transpose.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fractal_nz.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fractal_z.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fractal_zz.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fractal_z_tbe.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fracz_hwcn.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fracz_nchw.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fracz_nhwc.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_hwcn_c1hwncoc0.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_nc1hwc0_nchw.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_nc1hwc0_nhwc.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_fz_c04.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_nchw_nc1hwc0.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_nhwc_nc1hwc0.cc"
    "${AIR_CODE_DIR}/base/formats/format_transfers/format_transfer_transpose.cc"
    "${AIR_CODE_DIR}/base/formats/formats.cc"
    "${AIR_CODE_DIR}/base/formats/ge_format_util.cc"
    "${AIR_CODE_DIR}/base/formats/register_format_transfer.cc"
    "${AIR_CODE_DIR}/base/formats/utils/formats_trans_utils.cc"
)

set(SRC_LIST
    "common/python_runtime/ge_python_runtime_manager.cc"
    "${AIR_CODE_DIR}/parser/parser/onnx/python_onnx_plugin_bridge/onnx_plugin_bridge_loader.cc"
    "common/b_cast/b_cast.cc"
    "common/plugin/runtime_plugin_loader.cc"
    "common/plugin/plugin_caller.cc"
    "common/omg_util/omg_util.cc"
    "common/context/properties_manager.cc"
    "common/op/transop_util.cc"
    "common/single_op_parser.cc"
    "common/platform_info_util/platform_info_util.cc"
    "common/op_tiling/op_tiling_rt2.cc"
    "common/op_tiling/tiling_memcheck.cc"
    "common/op_tiling/tiling_dfx.cc"
    "common/error_tracking/error_tracking.cc"
    "graph/bin_cache/node_bin_selector_factory.cc"
    "graph/bin_cache/node_compile_cache_module.cc"
    "graph/bin_cache/op_binary_cache.cc"
    "host_cpu_engine/host_cpu_engine.cc"
    "common/option_supportion_checker/option_supportion_checker.cc"
    "${AIR_CODE_DIR}/compiler/graph/fusion/pass/fusion_pass_reg.cc"
    "${AIR_CODE_DIR}/compiler/graph/fusion/pass/pass_registry.cc"
    "${AIR_CODE_DIR}/compiler/graph/fusion/pass/fusion_priority_cache.cc"
)

set(OM2_COMMON_SRCS
        "common/helper/om2/om2_utils.cc"
        "common/helper/visual_json_converter.cc"
)

# Recurse into info_collect/kernel so builder registration objects enter the shared generator directly.
file(GLOB_RECURSE OM2_GENERATOR_SRCS CONFIGURE_DEPENDS
        "common/om2/codegen/*.cc"
        "common/om2/dynamic_codegen/*.cc"
        "common/helper/om2_package_helper.cc"
        "common/helper/om2_dynamic_package_helper.cc"
)
set(OM2_MODEL_API_HEADER "${AIR_CODE_DIR}/inc/framework/om2/model_api/om2_model_api.h")
set(OM2_MODEL_API_UTILS_HEADER "${CMAKE_CURRENT_SOURCE_DIR}/common/om2/om2_model_api_utils.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${OM2_MODEL_API_HEADER}" "${OM2_MODEL_API_UTILS_HEADER}")
file(READ "${OM2_MODEL_API_HEADER}" OM2_MODEL_API_CONTENT)
file(READ "${OM2_MODEL_API_UTILS_HEADER}" OM2_MODEL_API_UTILS_CONTENT)
# Generated pbody uses the API header shipped in its source artifacts.
string(REPLACE "framework/om2/model_api/om2_model_api.h" "om2_model_api.h"
       OM2_MODEL_API_UTILS_CONTENT "${OM2_MODEL_API_UTILS_CONTENT}")
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/common/om2/codegen/om2_model_api_resource.cc.in"
               "${CMAKE_CURRENT_BINARY_DIR}/om2_model_api_resource.cc" @ONLY)
list(APPEND OM2_GENERATOR_SRCS "${CMAKE_CURRENT_BINARY_DIR}/om2_model_api_resource.cc")

set(OM2_KERNEL_BIN_HEADER "${AIR_CODE_DIR}/inc/graph_metadef/graph/op_kernel_bin.h")
set(OM2_HOST_RESOURCE_HEADER "${AIR_CODE_DIR}/inc/graph_metadef/graph/host_resource/host_resource.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
        "${OM2_KERNEL_BIN_HEADER}" "${OM2_HOST_RESOURCE_HEADER}")
file(READ "${OM2_KERNEL_BIN_HEADER}" OM2_KERNEL_BIN_CONTENT)
file(READ "${OM2_HOST_RESOURCE_HEADER}" OM2_HOST_RESOURCE_CONTENT)
configure_file("${CMAKE_CURRENT_SOURCE_DIR}/common/om2/codegen/om2_kernel_bin_resource.cc.in"
               "${CMAKE_CURRENT_BINARY_DIR}/om2_kernel_bin_resource.cc" @ONLY)
list(APPEND OM2_GENERATOR_SRCS "${CMAKE_CURRENT_BINARY_DIR}/om2_kernel_bin_resource.cc")

# OM2 变量转换源码内嵌：47 个单元按依赖序拼接进 <model>_var_mgr.cpp 的转换段。
# 不使用 configure_file：这些源码内含 316 个 '@'，@ONLY 仍会误解析 @VAR@ 形式，
# 故由 file(WRITE)/file(APPEND) 直接生成资源文件。
set(OM2_VAR_TRANS_UNITS
        "runtime/om2/formats/om2_register_format_transfer.h"
        "runtime/om2/formats/om2_register_format_transfer.cc"
        "runtime/om2/formats/utils/om2_formats_definitions.h"
        "runtime/om2/formats/utils/om2_formats_trans_utils.h"
        "runtime/om2/formats/utils/om2_formats_trans_utils.cc"
        "runtime/om2/formats/om2_formats.h"
        "runtime/om2/formats/om2_formats.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_c1hwncoc0_hwcn.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_c1hwncoc0_hwcn.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_dhwcn_fractal_z_3D.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_dhwcn_fractal_z_3D.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_dhwnc_fractal_z_3D_transpose.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_dhwnc_fractal_z_3D_transpose.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_nz.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_nz.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_z.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_z.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_z_tbe.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_z_tbe.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_zz.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fractal_zz.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fracz_hwcn.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fracz_hwcn.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fracz_nchw.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fracz_nchw.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fracz_nhwc.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fracz_nhwc.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_transpose.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_transpose.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fz_c04.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_fz_c04.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_hwcn_c1hwncoc0.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_hwcn_c1hwncoc0.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nc1hwc0_nchw.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nc1hwc0_nchw.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nc1hwc0_nhwc.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nc1hwc0_nhwc.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nchw_nc1hwc0.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nchw_nc1hwc0.cc"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nhwc_nc1hwc0.h"
        "runtime/om2/formats/format_transfers/om2_format_transfer_nhwc_nc1hwc0.cc"
        "runtime/om2/common/fp16_t/om2_fp16_t.h"
        "runtime/om2/common/fp16_t/om2_fp16_t.cc"
        "runtime/om2/common/math/om2_hif8_t.h"
        "runtime/om2/common/math/om2_hif8_t.cc"
        "runtime/om2/common/datatype_transfer/om2_datatype_transfer.h"
        "runtime/om2/common/datatype_transfer/om2_datatype_transfer.cc"
)
set(OM2_VAR_TRANS_RESOURCE "${CMAKE_CURRENT_BINARY_DIR}/om2_var_trans_resource.cc")
file(WRITE "${OM2_VAR_TRANS_RESOURCE}"
     "// OM2 变量转换源码资源，由 base/CMakeLists.txt 在 configure 阶段生成，勿手改\n"
     "#include <map>\n#include <string>\n#include <string_view>\n\nnamespace ge {\n"
     "const std::map<std::string, std::string_view> &GetVarTransSources() {\n"
     "  static const std::map<std::string, std::string_view> kSources = {\n")
foreach(_om2_vt_unit ${OM2_VAR_TRANS_UNITS})
  file(READ "${AIR_CODE_DIR}/${_om2_vt_unit}" _om2_vt_content)
  file(APPEND "${OM2_VAR_TRANS_RESOURCE}"
       "    {\"${_om2_vt_unit}\", R\"VT_SRC(\n${_om2_vt_content}\n)VT_SRC\"},\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${AIR_CODE_DIR}/${_om2_vt_unit}")
endforeach()
file(APPEND "${OM2_VAR_TRANS_RESOURCE}"
     "  };\n  return kSources;\n}\n}  // namespace ge\n")
list(APPEND OM2_GENERATOR_SRCS "${OM2_VAR_TRANS_RESOURCE}")

# OM2 线程池源码内嵌：逐字拼进 <model>_var_mgr.cpp。.h 必须在 .cc 前（类定义先于类外定义）。
# 与 OM2_VAR_TRANS_UNITS 分开：后者有严格的依赖排序语义（SelectUnits 按 FormatUnitNames()
# 原序过滤、FixedUnits() 打头），且 GetVarTransSources() 的名字就限定了语义。
set(OM2_VAR_MGR_UNITS
        "runtime/om2/om2_thread_pool.h"
        "runtime/om2/om2_thread_pool.cc"
)
set(OM2_VAR_MGR_RESOURCE "${CMAKE_CURRENT_BINARY_DIR}/om2_var_mgr_resource.cc")
file(WRITE "${OM2_VAR_MGR_RESOURCE}"
     "// OM2 变量准备内嵌源码资源，由 base/CMakeLists.txt 在 configure 阶段生成，勿手改\n"
     "#include <map>\n#include <string>\n#include <string_view>\n\nnamespace ge {\n"
     "const std::map<std::string, std::string_view> &GetOm2ThreadPoolSources() {\n"
     "  static const std::map<std::string, std::string_view> kSources = {\n")
foreach(_om2_vm_unit ${OM2_VAR_MGR_UNITS})
  file(READ "${AIR_CODE_DIR}/${_om2_vm_unit}" _om2_vm_content)
  file(APPEND "${OM2_VAR_MGR_RESOURCE}"
       "    {\"${_om2_vm_unit}\", R\"VM_SRC(\n${_om2_vm_content}\n)VM_SRC\"},\n")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${AIR_CODE_DIR}/${_om2_vm_unit}")
endforeach()
file(APPEND "${OM2_VAR_MGR_RESOURCE}"
     "  };\n  return kSources;\n}\n}  // namespace ge\n")
list(APPEND OM2_GENERATOR_SRCS "${OM2_VAR_MGR_RESOURCE}")
# Runtime assets shipped with dynamic OM2; preserve the original five hot objects before the two Load-only units.
set(OM2_DYNAMIC_RUNTIME_RESOURCE "${CMAKE_CURRENT_BINARY_DIR}/om2_dynamic_runtime_resource.cc")
set(_om2_dynamic_runtime "${CMAKE_CURRENT_SOURCE_DIR}/common/om2/dynamic_runtime")
set(OM2_DYNAMIC_RUNTIME_ASSETS
    "multithread/om2_dyn_worker_pool.h|runtime/multithread/om2_dyn_worker_pool.h|kFixed|kNone"
    "multithread/om2_dyn_multithread_schedule.h|runtime/multithread/om2_dyn_multithread_schedule.h|kFixed|kNone"
    "om2_dyn_diagnostics.h|runtime/om2_dyn_diagnostics.h|kFixed|kNone"
    "om2_dyn_runtime_api.h|runtime/om2_dyn_runtime_api.h|kFixed|kModelPreamble"
    "om2_dyn_common.h.in|runtime/om2_dyn_common.h|kFixed|kModelPreamble"
    "om2_dyn_runtime_internal.h.in|runtime/om2_dyn_runtime_internal.h|kFixed|kNone"
    "om2_dyn_runtime_detail.h|runtime/om2_dyn_runtime_detail.h|kFixed|kNone"
    "om2_dyn_program_body_base.h|runtime/om2_dyn_program_body_base.h|kFixed|kModelBase"
    "om2_dyn_runtime.cc.in|runtime/om2_dyn_runtime.cc|kFixed|kNone"
    "om2_dyn_kernel_context.cc.in|runtime/om2_dyn_kernel_context.cc|kFixed|kNone"
    "om2_dyn_bindings.cc.in|runtime/om2_dyn_bindings.cc|kFixed|kNone"
    "om2_dyn_constants.cc.in|runtime/om2_dyn_constants.cc|kFixed|kNone"
    "multithread/om2_dyn_planner.cc.in|runtime/multithread/om2_dyn_planner.cc|kFixed|kNone"
    "multithread/om2_dyn_load.cc.in|runtime/multithread/om2_dyn_load.cc|kFixed|kNone"
    "register/kernel_registry.h.in|register/kernel_registry.h|kFixed|kNone"
    "multithread/om2_dyn_program_body_mt.h|runtime/multithread/om2_dyn_program_body_mt.h|kModel|kModelBase")
file(GLOB _om2_kernel_headers CONFIGURE_DEPENDS RELATIVE "${_om2_dynamic_runtime}"
     "${_om2_dynamic_runtime}/kernel/*.h")
foreach(_om2_kernel IN LISTS _om2_kernel_headers)
  if(_om2_kernel STREQUAL "kernel/om2_dyn_calc_tensor_size.h" OR
     _om2_kernel STREQUAL "kernel/om2_dyn_resolve_func_handle.h" OR
     _om2_kernel STREQUAL "kernel/om2_dyn_identity.h")
    set(_om2_kernel_owner "kModel")
    set(_om2_kernel_stage "kModelKernel")
  else()
    set(_om2_kernel_owner "kRuntime")
    set(_om2_kernel_stage "kRuntimeInitKernel")
  endif()
  list(APPEND OM2_DYNAMIC_RUNTIME_ASSETS "${_om2_kernel}|runtime/${_om2_kernel}|${_om2_kernel_owner}|${_om2_kernel_stage}")
endforeach()
set(_om2_dynamic_metadata "#ifndef OM2_DYNAMIC_ASSET_METADATA_H_\n#define OM2_DYNAMIC_ASSET_METADATA_H_\n#include <array>\n#include <string_view>\n#include <utility>\nnamespace gert { namespace om2 { namespace asset_paths {\n")
set(_om2_dynamic_sources "")
set(_om2_dynamic_source_count 0)
set(_om2_dynamic_runtime_content "#include \"common/om2/dynamic_codegen/runtime_source_emitter.h\"\n#include \"om2_dynamic_asset_metadata.h\"\nnamespace gert { namespace om2 { namespace {\nconstexpr DynamicRuntimeAsset kDynamicRuntimeAssets[] = {\n")
foreach(_om2_asset IN LISTS OM2_DYNAMIC_RUNTIME_ASSETS)
  string(REPLACE "|" ";" _om2_fields "${_om2_asset}")
  list(GET _om2_fields 0 _om2_unit)
  list(GET _om2_fields 1 _om2_artifact)
  list(GET _om2_fields 2 _om2_owner)
  list(GET _om2_fields 3 _om2_stage)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_om2_dynamic_runtime}/${_om2_unit}")
  file(READ "${_om2_dynamic_runtime}/${_om2_unit}" _om2_source)
  string(FIND "${_om2_source}" ")OM2_DYN_SRC\"" _om2_delimiter_pos)
  if(NOT _om2_delimiter_pos EQUAL -1)
    message(FATAL_ERROR "OM2 runtime resource delimiter collision in ${_om2_unit}")
  endif()
  get_filename_component(_om2_asset_name "${_om2_artifact}" NAME)
  string(REGEX REPLACE "\\.(h|cc)$" "" _om2_asset_id "${_om2_asset_name}")
  string(MAKE_C_IDENTIFIER "${_om2_asset_id}" _om2_asset_id)
  string(APPEND _om2_dynamic_metadata "inline constexpr std::string_view ${_om2_asset_id} = \"${_om2_artifact}\";\n")
  if(_om2_artifact MATCHES "\\.cc$")
    set(_om2_role "kRuntimeSource")
    math(EXPR _om2_dynamic_source_count "${_om2_dynamic_source_count} + 1")
    string(APPEND _om2_dynamic_sources "{asset_paths::${_om2_asset_id}, \"${_om2_asset_id}.o\"},\n")
  else()
    set(_om2_role "kHeader")
  endif()
  string(APPEND _om2_dynamic_runtime_content "{asset_paths::${_om2_asset_id}, R\"OM2_DYN_SRC(${_om2_source})OM2_DYN_SRC\", DynamicRuntimeAssetOwner::${_om2_owner}, GeneratedFileRole::${_om2_role}, SourceIncludeStage::${_om2_stage}},\n")
endforeach()
string(APPEND _om2_dynamic_runtime_content "};\n}\nconst DynamicRuntimeAsset *GetDynamicRuntimeAssets(size_t &count) {\ncount = sizeof(kDynamicRuntimeAssets) / sizeof(kDynamicRuntimeAssets[0]);\nreturn kDynamicRuntimeAssets;\n}\n} }\n")
set(_om2_previous_runtime_content "")
if(EXISTS "${OM2_DYNAMIC_RUNTIME_RESOURCE}")
  file(READ "${OM2_DYNAMIC_RUNTIME_RESOURCE}" _om2_previous_runtime_content)
endif()
if(NOT _om2_previous_runtime_content STREQUAL _om2_dynamic_runtime_content)
  file(WRITE "${OM2_DYNAMIC_RUNTIME_RESOURCE}" "${_om2_dynamic_runtime_content}")
endif()
string(APPEND _om2_dynamic_metadata "}\nconstexpr std::array<std::pair<std::string_view, std::string_view>, ${_om2_dynamic_source_count}U> kDynamicRuntimeSourceMetadata{{\n${_om2_dynamic_sources}}};\n} }\n#endif\n")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/om2_dynamic_asset_metadata.h" CONTENT "${_om2_dynamic_metadata}")
list(APPEND OM2_GENERATOR_SRCS "${OM2_DYNAMIC_RUNTIME_RESOURCE}")

set(SRC_BASE_LIST
    "common/context/ctx.cc"
    "common/context/local_context.cc"
    "common/helper/file_saver.cc"
    "common/tbe_handle_store/cust_aicpu_kernel_store.cc"
    "common/debug/memory_dumper.cc"
    "common/dump/dump_manager.cc"
    "common/dump/dump_op.cc"
    "common/dump/exception_dumper.cc"
    "common/dump/dump_properties.cc"
    "common/fmk_error_codes.cc"
    "common/aclrt_malloc_helper.cc"
    "common/const_place_holder_utils/const_place_holder_utils.cc"
    "common/datatype_transfer/datatype_transfer.cc"
    "common/fp16_t/fp16_t.cc"
    "common/math/hif8_t.cc"
    "common/plugin/datatype_util.cc"
    "common/plugin/op_tiling_manager.cc"
    "common/ge_inner_error_codes.cc"
    "common/helper/model_helper.cc"
    "common/helper/model_save_utils.cc"
    "common/helper/custom_op_registry_builder.cc"
    "common/helper/custom_op_so_loader.cc"
    "common/helper/model_custom_kernels_helper.cc"
    "common/helper/python_custom_op_package_helper.cc"
    "common/helper/pre_model_helper.cc"
    "common/helper/nano_model_save_helper.cc"
    "common/helper/om_file_helper.cc"
    "common/tbe_handle_store/kernel_store.cc"
    "common/model/ge_model.cc"
    "common/model/model_introduction.cc"
    "common/model/model_compress_manager.cc"
    "common/model/tlv/model_tensor_descs_value.cc"
    "common/model/tlv/vec_int_int_value.cc"
    "common/model/tlv/vec_int_value.cc"
    "common/model/tlv/vec_str_value.cc"
    "common/model/ge_root_model.cc"
    "common/model/external_allocator_manager.cc"
    "common/global_variables/diagnose_switch.cc"
    "exec_runtime/execution_runtime_utils.cc"
    "common/helper/model_parser_base.cc"
    "common/helper/model_saver.cc"
    "common/op/ge_op_utils.cc"
    "common/tbe_handle_store/tbe_kernel_store.cc"
    "common/kernel_handles_manager/aicore_kernel_handles_manager.cc"
    "common/kernel_handles_manager/aicpu_kernel_handles_manager.cc"
    "common/kernel_handles_manager/cust_aicpu_kernel_handles_manager.cc"
    "common/kernel_handles_manager/kernel_handles_manager.cc"
    "common/kernel_handles_manager/kernel_handle_utils.cc"
    "common/thread_pool/thread_pool.cc"
    "common/types.cc"
    "common/util.cc"
    "common/proto_util/proto_util.cc"
    "common/file_constant_utils/file_constant_utils.cc"
    "common/tbe_handle_store/tbe_handle_store.cc"
    "common/tbe_handle_store/bin_register_utils.cc"
    "graph/manager/graph_var_manager.cc"
    "graph/manager/session_id_manager.cc"
    "graph/manager/graph_external_weight_manager.cc"
    "graph/manager/graph_manager_utils.cc"
    "graph/build/memory/var_mem_assign_util.cc"
    "graph/unfold/graph_unfolder.cc"
    "common/profiling/profiling_properties.cc"
    "common/profiling/global_profiler.cc"
    "common/profiling/device_memory_recorder.cc"
    "common/dump/global_dumper.cc"
    "common/profiling/profiling_definitions.cc"
    "common/op_so_store/op_so_store.cc"
    "common/preload/partition/model_partition_base.cc"
    "common/preload/partition/model_desc_partition.cc"
    "common/preload/partition/model_desc_extend_partition.cc"
    "common/preload/partition/model_kernel_args_partition.cc"
    "common/preload/partition/model_kernel_bin_partition.cc"
    "common/preload/partition/model_task_desc_partition.cc"
    "common/preload/partition/nano_task_desc_partition.cc"
    "common/preload/task_info/pre_generate_task_registry.cc"
    "common/preload/task_info/pre_task_status.cc"
    "common/preload/task_info/aicore/aicore_task_info.cc"
    "common/preload/task_info/aicore/nano_aicore_task_info.cc"
    "common/preload/task_info/aicpu/nano_hostfunc_task_info.cc"
    "common/preload/task_info/aicpu/nano_hostfunc_param.cc"
    "common/preload/task_info/rts/nano_default_task_info.cc"
    "common/preload/dbg/nano_dbg_data.cc"
    "common/preload/model/pre_model_utils.cc"
    "common/preload/model/pre_davinci_model.cc"
    "common/preload/model/nano_davinci_model.cc"
    "common/preload/model/pre_model_partition_utils.cc"
    "common/preload/elf/elf_data.cc"
    "common/allocator/stream_allocator.cc"
    "common/allocator/notify_allocator.cc"
    "common/allocator/event_allocator.cc"
    "common/memory/external_weight_desc_impl.cc"
    "common/memory/mem_type_utils.cc"
    "common/memory/feature_memory_impl.cc"
    "common/memory/tensor_trans_utils.cc"
    "common/host_resource_center/host_resource_center.cc"
    "common/host_resource_center/host_resource_serializer.cc"
    "common/host_resource_center/tiling_resource_manager.cc"
    "common/host_resource_center/weight_manager.cc"
    "common/option_register.cc"
    "common/error_registry/error_registry.cc"
    "common/ge_api_error_codes.cc"
    "common/atrace/atracing_reporter.cpp"
    "common/atrace/scope_tracing_recorder.cpp"
    "common/atrace/tracing_recorder.cpp"
    "common/atrace/tracing_recorder_manager.cpp"
)

# mobile om 转换器(omc): 仅 Kirin mobile soc 场景使用的离线转换能力。
# ascend031 设备形态不链 crypto_static(embed 立方体 libcrypto.a 为硬浮点 ABI, 与软浮点 so 冲突);
# 闭源 legacy 形态(BUILD_OPEN_PROJECT/ENABLE_OPEN_SRC 均关)不引入 openssl 三方件。
if ((NOT "${PRODUCT}" STREQUAL "ascend031") AND (BUILD_OPEN_PROJECT OR ENABLE_OPEN_SRC))
    set(ENABLE_OMC_MOBILE ON)
    list(APPEND SRC_BASE_LIST
        "common/helper/mobile_model_helper.cc"
        "common/helper/mobile/compatible_info_v2.cc"
        "common/helper/mobile/compiled_model.cc"
        "common/helper/mobile/compiled_target_saver.cc"
        "common/helper/mobile/compiled_target.cc"
        "common/helper/mobile/kernelbin_info.cc"
        "common/helper/mobile/large_memory_ops.cc"
        "common/helper/mobile/model_buffer_helper.cc"
        "common/helper/mobile/model_file_saver.cc"
        "common/helper/mobile/model.cc"
    )
endif ()

if (NOT ENABLE_D AND NOT ENABLE_ACL)
############ libge_common.so ############
add_library(ge_common SHARED
    ${SRC_LIST}
    ${OM2_COMMON_SRCS}
)

add_dependencies(ge_common
    graphengine_protos
)

target_compile_definitions(ge_common PRIVATE
    PROTOBUF_INLINE_NOT_IN_HEADERS=0
    HOST_VISIBILITY
    FMK_SUPPORT_DUMP
    OS_CENTOS
    google=ascend_private
    FUNC_VISIBILITY
    CMAKE_BINARY_DIR=\"${CMAKE_BINARY_DIR}\"
)

target_compile_options(ge_common PRIVATE ${AIR_COMMON_DYNAMIC_COMPILE_OPTION})

target_include_directories(ge_common PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AIR_CODE_DIR}
    ${AIR_CODE_DIR}/inc
    ${AIR_CODE_DIR}/inc/graph_metadef
    ${AIR_CODE_DIR}/inc/graph_metadef/external
    ${AIR_CODE_DIR}/inc/external
    ${AIR_CODE_DIR}/inc/external/ge/fusion/pass
    ${AIR_CODE_DIR}/inc/framework
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/proto/graphengine_protos
    ${CMAKE_BINARY_DIR}/proto/metadef_protos
    ${ASCGEN_DIR}/inc
    ${TOP_DIR}/metadef/inc
    ${TOP_DIR}/runtime/include/external
    ${TOP_DIR}/runtime/include/external/acl/error_codes
)

target_link_options(ge_common PRIVATE
    -Wl,-Bsymbolic
    -Wl,--exclude-libs,libminizip.a
    -Wl,--exclude-libs,libz.a
)

target_link_libraries(ge_common
    PRIVATE
        ge_intf_pub
        msprof_headers
        runtime_headers
        $<$<TARGET_EXISTS:hccl_headers>:hccl_headers>
        $<$<TARGET_EXISTS:aicpu_headers>:aicpu_headers>
        $<$<TARGET_EXISTS:datagw_headers>:datagw_headers>
        static_mmpa
        -Wl,--no-as-needed
        graph
        register
        ge_common_base
        ascend_protobuf
        c_sec
        error_manager
        unified_dlog
        platform
        -Wl,--as-needed
        json
        $<$<NOT:$<STREQUAL:${TARGET_SYSTEM_NAME},Android>>:-lrt>
        -ldl
        ${AIR_COMMON_LINK_OPTION}
    PUBLIC
        $<BUILD_INTERFACE:air_headers>
        $<BUILD_INTERFACE:ge_metadef_headers>
)

############ libge_common_base.so ############
add_library(ge_common_base SHARED
    ${SRC_BASE_LIST}
    ${SRC_FORMAT_TRANSFERS}
    ${PYTHON_CUSTOM_OP_PROTO_SRCS}
)

add_dependencies(ge_common_base
    graphengine_protos
    python_custom_op_protos
)

target_compile_definitions(ge_common_base PRIVATE
    PROTOBUF_INLINE_NOT_IN_HEADERS=0
    HOST_VISIBILITY
    FMK_SUPPORT_DUMP
    OS_CENTOS
    google=ascend_private
    FUNC_VISIBILITY
)

target_compile_options(ge_common_base PRIVATE ${AIR_COMMON_DYNAMIC_COMPILE_OPTION})

target_include_directories(ge_common_base PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AIR_CODE_DIR}
    ${AIR_CODE_DIR}/inc
    ${AIR_CODE_DIR}/inc/external
    ${AIR_CODE_DIR}/inc/framework
    ${AIR_CODE_DIR}/inc/graph_metadef
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/proto/graphengine_protos
    ${PYTHON_CUSTOM_OP_PROTO_INCLUDE_DIR}
    ${TOP_DIR}/runtime/pkg_inc
    ${TOP_DIR}/metadef/inc
    ${TOP_DIR}/air/inc/external
    ${TOP_DIR}/runtime/include/external
    ${TOP_DIR}/runtime/include/external/acl
    ${TOP_DIR}/runtime/include/external/acl/error_codes
)

target_link_options(ge_common_base PRIVATE
    -Wl,-Bsymbolic
)

target_link_libraries(ge_common_base
    PUBLIC
        ge_metadef_headers
)

target_link_libraries(ge_common_base
    PRIVATE
        ge_intf_pub
        msprof_headers
        adump_headers
        runtime_headers
        $<$<TARGET_EXISTS:datagw_headers>:datagw_headers>
        $<$<TARGET_EXISTS:aicpu_headers>:aicpu_headers>
        static_mmpa
        -Wl,--no-as-needed
        runtime
        acl_rt
        graph_base
        ascend_protobuf
        c_sec
        acl_rt
        error_manager
        unified_dlog
        platform
        $<$<STREQUAL:${GE_DT},>:ascend_dump>$<$<BOOL:${GE_DT}>:profiler_stub>
        exe_graph
        lowering
        $<$<AND:$<NOT:$<BOOL:${MDC_COMPILE_RUNTIME}>>,$<NOT:$<STREQUAL:${PRODUCT},ascend031>>,$<NOT:$<STREQUAL:${ENABLE_TEST},True>>>:atrace_share>
        -Wl,--as-needed
        json
        $<$<NOT:$<STREQUAL:${TARGET_SYSTEM_NAME},Android>>:-lrt>
        -ldl
        $<$<BOOL:${ENABLE_OMC_MOBILE}>:crypto_static>
        ${AIR_COMMON_LINK_OPTION}
    PUBLIC
        air_headers
        $<$<NOT:$<BOOL:${MDC_COMPILE_RUNTIME}>>:atrace_headers>
)

############ libom2_generator.so ############
add_library(om2_generator SHARED
    ${OM2_GENERATOR_SRCS}
)

add_dependencies(om2_generator
    graphengine_protos
)

target_compile_definitions(om2_generator PRIVATE
    PROTOBUF_INLINE_NOT_IN_HEADERS=0
    HOST_VISIBILITY
    FMK_SUPPORT_DUMP
    OS_CENTOS
    google=ascend_private
    FUNC_VISIBILITY
    CMAKE_BINARY_DIR=\"${CMAKE_BINARY_DIR}\"
)

target_compile_options(om2_generator PRIVATE ${AIR_COMMON_DYNAMIC_COMPILE_OPTION})

target_include_directories(om2_generator PRIVATE
    ${CMAKE_CURRENT_BINARY_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AIR_CODE_DIR}
    ${AIR_CODE_DIR}/inc
    ${AIR_CODE_DIR}/inc/graph_metadef
    ${AIR_CODE_DIR}/inc/graph_metadef/external
    ${AIR_CODE_DIR}/inc/external
    ${AIR_CODE_DIR}/inc/framework
    ${AIR_CODE_DIR}/runtime/v2
    ${AIR_CODE_DIR}/runtime/v2/engine
    ${AIR_CODE_DIR}/runtime/v1
    ${AIR_CODE_DIR}/base/common/om2/dynamic_codegen
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/proto/graphengine_protos
    ${CMAKE_BINARY_DIR}/proto/metadef_protos
    ${ASCGEN_DIR}/inc
    ${TOP_DIR}/metadef/inc
    ${TOP_DIR}/runtime/include/external
    ${TOP_DIR}/runtime/include/external/acl/error_codes
)

target_link_options(om2_generator PRIVATE
    -Wl,-Bsymbolic
    -Wl,--exclude-libs,libminizip.a
    -Wl,--exclude-libs,libz.a
)

target_link_libraries(om2_generator
    PRIVATE
        ge_intf_pub
        msprof_headers
        runtime_headers
        $<$<TARGET_EXISTS:hccl_headers>:hccl_headers>
        $<$<TARGET_EXISTS:aicpu_headers>:aicpu_headers>
        $<$<TARGET_EXISTS:datagw_headers>:datagw_headers>
        static_mmpa
        -Wl,--no-as-needed
        gert
        ge_common
        ge_common_base
        graph
        exe_graph
        lowering
        register
        ascend_protobuf
        c_sec
        error_manager
        unified_dlog
        platform
        -Wl,--as-needed
        json
        # Embed compile-side serialization and ZIP support in the generator.
        gert_model_data_serializer
        minizip_static
        gert_model_data_serializer
        $<$<TARGET_EXISTS:crypto_static>:crypto_static>
        $<$<NOT:$<STREQUAL:${TARGET_SYSTEM_NAME},Android>>:-lrt>
        -ldl
        ${AIR_COMMON_LINK_OPTION}
    PUBLIC
        $<BUILD_INTERFACE:air_headers>
        $<BUILD_INTERFACE:ge_metadef_headers>
)

############ libge_common.a ############
add_library(ge_common_static STATIC
    ${SRC_LIST}
    ${SRC_BASE_LIST}
    ${SRC_FORMAT_TRANSFERS}
    ${PYTHON_CUSTOM_OP_PROTO_SRCS}
)

add_dependencies(ge_common_static
    graphengine_protos
    python_custom_op_protos
)

target_compile_definitions(ge_common_static PRIVATE
    PROTOBUF_INLINE_NOT_IN_HEADERS=0
    HOST_VISIBILITY
    FMK_SUPPORT_DUMP
    OS_CENTOS
    google=ascend_private
    $<IF:$<STREQUAL:${TARGET_SYSTEM_NAME},Windows>,OS_TYPE=WIN,OS_TYPE=0>
    $<$<STREQUAL:${TARGET_SYSTEM_NAME},Windows>:SECUREC_USING_STD_SECURE_LIB=0 NOMINMAX>
    LOG_CPP
    FUNC_VISIBILITY
)

target_compile_options(ge_common_static PRIVATE
    $<$<OR:$<STREQUAL:${TARGET_SYSTEM_NAME},Linux>,$<STREQUAL:${TARGET_SYSTEM_NAME},Android>>:${AIR_COMMON_DYNAMIC_COMPILE_OPTION}>
    $<$<AND:$<STREQUAL:${TARGET_SYSTEM_NAME},Windows>,$<STREQUAL:${CMAKE_CONFIGURATION_TYPES},Debug>>:/MTd>
    $<$<AND:$<STREQUAL:${TARGET_SYSTEM_NAME},Windows>,$<STREQUAL:${CMAKE_CONFIGURATION_TYPES},Release>>:/MT>
)

target_include_directories(ge_common_static PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AIR_CODE_DIR}/inc
    ${AIR_CODE_DIR}/inc/graph_metadef
    ${AIR_CODE_DIR}/inc/external
    ${AIR_CODE_DIR}/inc/framework
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/proto/graphengine_protos
    ${PYTHON_CUSTOM_OP_PROTO_INCLUDE_DIR}
    ${ASCGEN_DIR}/inc
    ${METADEF_DIR}/pkg_inc
)

target_link_libraries(ge_common_static PRIVATE
    ge_intf_pub
    slog_headers
    msprof_headers
    adump_headers
    runtime_headers
    mmpa_headers
    ge_metadef_headers
    datagw_headers
    error_manager_headers
    ascend_protobuf_static
    json
    $<$<STREQUAL:${GE_DT},>:ascend_dump>$<$<BOOL:${GE_DT}>:profiler_stub>
    c_sec
    $<$<NOT:$<STREQUAL:${TARGET_SYSTEM_NAME},Android>>:-lrt>
    -ldl
)

else ()
############ libge_common.so w/static protobuf ############
add_library(ge_common SHARED
    ${SRC_LIST}
)
add_dependencies(ge_common
    graphengine_protos
)

target_compile_definitions(ge_common PRIVATE
    PROTOBUF_INLINE_NOT_IN_HEADERS=0
    HOST_VISIBILITY
    FMK_SUPPORT_DUMP
    OS_CENTOS
    google=ascend_private
    LOG_CPP
    FUNC_VISIBILITY
)

target_compile_options(ge_common PRIVATE ${AIR_COMMON_DYNAMIC_COMPILE_OPTION})

target_include_directories(ge_common PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AIR_CODE_DIR}/inc
    ${AIR_CODE_DIR}/inc/external
    ${AIR_CODE_DIR}/inc/framework
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/proto/graphengine_protos
    ${CMAKE_BINARY_DIR}/proto/metadef_protos
    ${ASCGEN_DIR}/inc
    ${TOP_DIR}/runtime/include/external
    ${TOP_DIR}/runtime/include/external/acl/error_codes
)

target_link_options(ge_common PRIVATE
    -Wl,-Bsymbolic
    -Wl,--exclude-libs,libminizip.a
    -Wl,--exclude-libs,libz.a
)

target_link_libraries(ge_common
    PRIVATE
        ge_intf_pub
        msprof_headers
        runtime_headers
        datagw_headers
        ascend_protobuf_static
        -Wl,--no-as-needed
        graph
        register
        ge_common_base
        c_sec
        acl_rt
        error_manager
        unified_dlog
        platform
        static_mmpa
        -Wl,--as-needed
        json
        -lrt
        -ldl
        ${AIR_COMMON_LINK_OPTION}
    PUBLIC
        air_headers
)

############ libge_common_base.so w/static protobuf ############
add_library(ge_common_base SHARED
    ${SRC_BASE_LIST}
    ${SRC_FORMAT_TRANSFERS}
    ${PYTHON_CUSTOM_OP_PROTO_SRCS}
        common/memory/tensor_trans_utils.cc
        common/memory/tensor_trans_utils.h
)
add_dependencies(ge_common_base
    graphengine_protos
    python_custom_op_protos
)

target_compile_definitions(ge_common_base PRIVATE
    PROTOBUF_INLINE_NOT_IN_HEADERS=0
    HOST_VISIBILITY
    FMK_SUPPORT_DUMP
    OS_CENTOS
    google=ascend_private
    LOG_CPP
    FUNC_VISIBILITY
)

target_compile_options(ge_common_base PRIVATE ${AIR_COMMON_DYNAMIC_COMPILE_OPTION})

target_include_directories(ge_common_base PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AIR_CODE_DIR}/inc
    ${AIR_CODE_DIR}/inc/graph_metadef
    ${AIR_CODE_DIR}/inc/external
    ${AIR_CODE_DIR}/inc/framework
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/proto/graphengine_protos
    ${PYTHON_CUSTOM_OP_PROTO_INCLUDE_DIR}
    ${ASCGEN_DIR}/inc
    ${TOP_DIR}/air/inc/external
    ${TOP_DIR}/runtime/include/external
    ${TOP_DIR}/runtime/include/external/acl
    ${TOP_DIR}/runtime/include/external/acl/error_codes
)

target_link_options(ge_common_base PRIVATE
    -Wl,-Bsymbolic
)

target_link_libraries(ge_common_base
    PRIVATE
        ge_intf_pub
        msprof_headers
        runtime_headers
        datagw_headers
        ascend_protobuf_static
        -Wl,--no-as-needed
        runtime
        acl_rt
        graph_base
        c_sec
        error_manager
        unified_dlog
        platform
        static_mmpa
        $<$<AND:$<NOT:$<BOOL:${MDC_COMPILE_RUNTIME}>>,$<NOT:$<STREQUAL:${PRODUCT},ascend031>>,$<NOT:$<STREQUAL:${ENABLE_TEST},True>>>:atrace_share>
        -Wl,--as-needed
        json
        -lrt
        -ldl
        $<$<BOOL:${ENABLE_OMC_MOBILE}>:crypto_static>
        ${AIR_COMMON_LINK_OPTION}
    PUBLIC
        air_headers
        ge_metadef_headers
        $<$<NOT:$<BOOL:${MDC_COMPILE_RUNTIME}>>:atrace_headers>
)
endif ()


############ libge_common_base.a ############
if ("${PRODUCT}" STREQUAL "ascend031")
    target_clone(ge_common_base ge_common_base_static STATIC)

    add_dependencies(ge_common_base_static graphengine_protos python_custom_op_protos)

    target_compile_options(ge_common_base_static PRIVATE
        -Os
        -fvisibility=hidden
        -fvisibility-inlines-hidden
        -ffunction-sections
        -fdata-sections
    )

    set_target_properties(ge_common_base_static PROPERTIES
        OUTPUT_NAME ge_common_base
    )
endif ()


#############################################
set(STUB_HEADER_LIST
    ${AIR_CODE_DIR}/base/common/error_tracking/error_tracking.h
    ${AIR_CODE_DIR}/base/common/omg_util/omg_util.h
    ${AIR_CODE_DIR}/base/common/op_tiling/op_tiling_rt2.h
    ${AIR_CODE_DIR}/base/common/op_tiling/tiling_memcheck.h
    ${AIR_CODE_DIR}/base/common/op_tiling/tiling_dfx.h
    ${AIR_CODE_DIR}/base/common/plugin/runtime_plugin_loader.h
    ${AIR_CODE_DIR}/base/common/tbe_handle_store/bin_register_utils.h
    ${AIR_CODE_DIR}/base/host_cpu_engine/host_cpu_engine.h
    ${AIR_CODE_DIR}/base/common/platform_info_util/platform_info_util.h
)

list(TRANSFORM STUB_HEADER_LIST
    REPLACE "^.*/([^/]+)\\.h$" "${CMAKE_CURRENT_BINARY_DIR}/stub_\\1.cc"
    OUTPUT_VARIABLE STUB_SRC_LIST
)

add_custom_command(
    OUTPUT ${STUB_SRC_LIST}
    COMMAND echo "Generating ge_common_stub files."
            && ${HI_PYTHON} ${GE_METADEF_DIR}/../tests/graph_metadef/stub/gen_stubapi.py ${CMAKE_CURRENT_BINARY_DIR} ${STUB_HEADER_LIST}
            && echo "Generating stub files end."
)

add_custom_target(stub_ge_common DEPENDS ${STUB_SRC_LIST})

############ libge_common_stub.so w/static protobuf ############
add_library(ge_common_stub SHARED
    ${STUB_SRC_LIST}
    stub/stub_ge_python_runtime_manager.cc
)

add_dependencies(ge_common_stub stub_ge_common)

target_compile_definitions(ge_common_stub PRIVATE
    PROTOBUF_INLINE_NOT_IN_HEADERS=0
    HOST_VISIBILITY
    FMK_SUPPORT_DUMP
    OS_CENTOS
    google=ascend_private
    LOG_CPP
    FUNC_VISIBILITY
)

target_compile_options(ge_common_stub PRIVATE
    -fvisibility=default
    $<$<CONFIG:Release>:-O2> -fno-common -Wfloat-equal
    -Werror=return-type
    -Wno-unused-parameter
)

target_include_directories(ge_common_stub PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${AIR_CODE_DIR}/inc
    ${AIR_CODE_DIR}/inc/external
    ${AIR_CODE_DIR}/inc/framework
    ${CMAKE_BINARY_DIR}
    ${CMAKE_BINARY_DIR}/proto/graphengine_protos
    ${ASCGEN_DIR}/inc
)

target_link_options(ge_common_stub PRIVATE
    -Wl,-Bsymbolic
)

target_link_libraries(ge_common_stub
    PRIVATE
        ge_intf_pub
        slog_headers
        ge_metadef_headers
        runtime_headers
        msprof_headers
        mmpa_headers
        c_sec_headers
        error_manager_headers
        -lrt
        -ldl
    PUBLIC
        air_headers
)

set_target_properties(ge_common_stub PROPERTIES
    OUTPUT_NAME ge_common
    LIBRARY_OUTPUT_DIRECTORY stub
)


############ libge_common_stub.a w/static protobuf ############
if ("${PRODUCT}" STREQUAL "ascend031")
    target_clone(ge_common_stub ge_common_static_stub STATIC)

    add_dependencies(ge_common_static_stub stub_ge_common)

    target_compile_options(ge_common_static_stub PRIVATE
        -ffunction-sections
        -fdata-sections
    )

    set_target_properties(ge_common_static_stub PROPERTIES
        OUTPUT_NAME ge_common
        ARCHIVE_OUTPUT_DIRECTORY stub
    )
endif ()


install(TARGETS ge_common_stub ${INSTALL_OPTIONAL}
    LIBRARY DESTINATION ${INSTALL_LIBRARY_DIR}/${CMAKE_SYSTEM_PROCESSOR}/stub
)
