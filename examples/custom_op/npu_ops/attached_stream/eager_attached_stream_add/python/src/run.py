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
"""Python 辅流 Add 自检驱动，与 C++ eager_attached_stream_add/session_run 对齐。

- 同一张图连续运行两组数据，逐元素校验全部 8192 个 FP32 输出：证明辅流上的 kernel 任务被正确执行，
  且主辅流 event 同步保证了输出搬运在 kernel 完成之后；
- 运行脚本从日志核对 ``PYTHON_ATTACHED_STREAM_EXECUTE_LAUNCHED=1 key=eager_aux main=<主流> aux=<辅流>``，
  且辅流地址不等于主流地址：证明 kernel 确实下发到了框架托管的辅流。

成功时打印 ``PASS: 2 cases (first run, second run)`` 并以 0 退出。
"""

from __future__ import annotations

import os
import traceback

from attached_stream_events import release_sync_events
from ge.es.graph_builder import GraphBuilder
from ge.ge_global import GeApi
from ge.graph import Tensor
from ge.graph.types import DataType, Format, Placement
from ge.session import Session

GRAPH_ID = 0
DEVICE_ID = int(os.environ.get("DEVICE_ID", "0"))
NUM_ELEMENTS = 8 * 1024
TOLERANCE = 1.0e-6


def build_graph():
    """构建 Data + Data -> PythonAttachedStreamAdd，输出描述由 infer_meta 推导。"""

    from es_custom import PythonAttachedStreamAdd

    builder = GraphBuilder("python_attached_stream_add")
    input_x = builder.create_input(
        index=0,
        name="data_x",
        data_type=DataType.DT_FLOAT,
        format=Format.FORMAT_ND,
        shape=[NUM_ELEMENTS],
    )
    input_y = builder.create_input(
        index=1,
        name="data_y",
        data_type=DataType.DT_FLOAT,
        format=Format.FORMAT_ND,
        shape=[NUM_ELEMENTS],
    )
    output_z = PythonAttachedStreamAdd(input_x, input_y)
    builder.set_graph_output(output_z, 0)
    return builder.build_and_reset()


def make_tensor(values):
    return Tensor(
        list(values),
        None,
        DataType.DT_FLOAT,
        Format.FORMAT_ND,
        [NUM_ELEMENTS],
        Placement.PLACEMENT_DEVICE,
    )


def make_case_data(sign):
    x = [sign * float(i % 17) for i in range(NUM_ELEMENTS)]
    y = [float(i % 7) for i in range(NUM_ELEMENTS)]
    return x, y


def check_output(output, x, y, label):
    dims = [int(d) for d in output.get_shape()]
    if dims != [NUM_ELEMENTS]:
        raise RuntimeError(
            "{}: expected ND [{}] output, got {}".format(label, NUM_ELEMENTS, dims)
        )
    actual = output.get_data()
    if len(actual) != NUM_ELEMENTS:
        raise RuntimeError(
            "{}: expected {} elements, got {}".format(label, NUM_ELEMENTS, len(actual))
        )
    for i in range(NUM_ELEMENTS):
        expected = x[i] + y[i]
        value = float(actual[i])
        if value != value or abs(value) == float("inf"):
            raise RuntimeError(
                "{}: output[{}] is not finite: {}".format(label, i, value)
            )
        if abs(value - expected) > TOLERANCE * (1.0 + abs(expected)):
            raise RuntimeError(
                "{}: output[{}] expected {}, got {}".format(label, i, expected, value)
            )
    print(
        "{}: checked all {} output elements against host reference".format(
            label, NUM_ELEMENTS
        ),
        flush=True,
    )


def run_valid_case(session, sign, label):
    x, y = make_case_data(sign)
    outputs = session.run_graph(GRAPH_ID, [make_tensor(x), make_tensor(y)])
    if len(outputs) != 1:
        raise RuntimeError(
            "{}: expected one output, got {}".format(label, len(outputs))
        )
    check_output(outputs[0], x, y, label)


def main() -> int:
    options = {
        "ge.exec.deviceId": str(DEVICE_ID),
        "ge.graphRunMode": "1",
    }
    ge_api = GeApi()
    ge_initialized = False
    try:
        ge_api.ge_initialize(options)
        ge_initialized = True
        session = None
        try:
            session = Session(options)
            session.add_graph(GRAPH_ID, build_graph())
            try:
                run_valid_case(session, 1.0, "first run")
                run_valid_case(session, -1.0, "second run")
            finally:
                session.remove_graph(GRAPH_ID)
        finally:
            session = None
            release_sync_events()
        print("PASS: 2 cases (first run, second run)", flush=True)
        return 0
    except Exception as error:  # noqa: BLE001
        print("FAIL: {}".format(error), flush=True)
        traceback.print_exc()
        return 1
    finally:
        if ge_initialized:
            ge_api.ge_finalize()


if __name__ == "__main__":
    raise SystemExit(main())
