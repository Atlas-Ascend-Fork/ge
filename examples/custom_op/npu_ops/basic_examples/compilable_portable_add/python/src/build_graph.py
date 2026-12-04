#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------

"""离线入口的构图步骤：用 ES GraphBuilder 构建与在线入口相同契约的图并导出 AIR。

图契约：两个 [8192] FP32 ND 输入 + 一个 PythonEagerCompilableAddCustom 节点，输出描述由 infer_meta 推导。
随后的 ATC 导入 Python 插件执行 compile 与 serialize，把 kernel binary 写入 OM。
"""

import logging
from pathlib import Path

from ge.es.graph_builder import GraphBuilder
from ge.graph.types import DataType, Format

NUM_ELEMENTS = 8192
AIR_PATH = (
    Path(__file__).resolve().parents[1]
    / "build"
    / "offline"
    / "output"
    / "python_eager_compilable_add.air"
)

logging.basicConfig(level=logging.INFO, format="%(message)s")
_LOGGER = logging.getLogger(__name__)


def build_graph():
    """构建 Data + Data -> PythonEagerCompilableAddCustom，返回 ge.graph.Graph。"""

    from es_custom import PythonEagerCompilableAddCustom

    builder = GraphBuilder("PythonEagerCompilableAddOfflineGraph")
    input_desc = {
        "data_type": DataType.DT_FLOAT,
        "format": Format.FORMAT_ND,
        "shape": [NUM_ELEMENTS],
    }
    input_x = builder.create_input(index=0, name="data_x", **input_desc)
    input_y = builder.create_input(index=1, name="data_y", **input_desc)
    output_z = PythonEagerCompilableAddCustom(input_x, input_y)
    builder.set_graph_output(output_z, 0)
    return builder.build_and_reset()


def main() -> int:
    graph = build_graph()
    AIR_PATH.parent.mkdir(parents=True, exist_ok=True)
    graph.save_to_air(str(AIR_PATH))
    if not AIR_PATH.is_file() or AIR_PATH.stat().st_size == 0:
        _LOGGER.error("AIR file was not generated: %s", AIR_PATH)
        return 1
    _LOGGER.info("PY_EAGER_AIR_BUILD=PASS path=%s", AIR_PATH)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
