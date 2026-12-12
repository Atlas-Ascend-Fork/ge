# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2025 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

add_library(kernel_load_platform SHARED ${AIR_CODE_DIR}/tests/depends/op_stub/so_stub/lib64/device/lib64/platform_so_stub.cc)

target_compile_options(kernel_load_platform PRIVATE ${AIR_COMMON_COMPILE_OPTION})

target_link_libraries(kernel_load_platform PRIVATE $<BUILD_INTERFACE:intf_llt_pub>)

add_dependencies(davinci_executor kernel_load_platform)
