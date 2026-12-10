# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

file(GLOB_RECURSE OFFLINE_GRAPH_SRC CONFIGURE_DEPENDS "*.cpp")
add_library(offline_graph_showcase OBJECT ${OFFLINE_GRAPH_SRC})
target_link_libraries(offline_graph_showcase PUBLIC ${ES_MATH} ${GRAPH} ${GRAPH_BASE} ${C_SEC} ${EAGER_STYLE_GRAPH_BUILDER_BASE})
target_compile_options(offline_graph_showcase PRIVATE -g -O0)
