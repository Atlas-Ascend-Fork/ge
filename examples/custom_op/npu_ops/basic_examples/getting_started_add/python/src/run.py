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
"""Python 入门 Add 自检驱动，与 C++ getting_started_add 对齐。

- 首次/再次运行复用同一张图，分别用两组数据连续执行，逐元素校验全部 8192 个 FP32 输出；
- 错误长度、错误 dtype 两个负例都应在 kernel 下发前被拒绝
  （infer_meta 在首次 run_graph 的图构建阶段触发，或 REG_OP 原型在构图/加图阶段拒绝）。

成功时打印 ``PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)``
并以 0 退出；任何构建/执行/校验失败以 1 退出。
"""

from __future__ import annotations

import os
import traceback

from ge.es.graph_builder import GraphBuilder
from ge.ge_global import GeApi
from ge.graph import Tensor
from ge.graph.types import DataType, Format, Placement
from ge.session import Session

GRAPH_ID = 0
REJECT_LENGTH_GRAPH_ID = 1
REJECT_DTYPE_GRAPH_ID = 2
DEVICE_ID = int(os.environ.get("DEVICE_ID", "0"))
NUM_ELEMENTS = 8 * 1024
TOLERANCE = 1.0e-6
# 负例清理（remove_graph）失败单独记录，不得计入 PASS。
CLEANUP_FAILURES = []


def build_graph(name, x_dtype, y_dtype, x_shape, y_shape):
    """构建 Data + Data -> PythonGettingStartedAdd，输出描述由 infer_meta 推导。"""

    from es_custom import PythonGettingStartedAdd

    builder = GraphBuilder(name)
    input_x = builder.create_input(
        index=0,
        name="data_x",
        data_type=x_dtype,
        format=Format.FORMAT_ND,
        shape=x_shape,
    )
    input_y = builder.create_input(
        index=1,
        name="data_y",
        data_type=y_dtype,
        format=Format.FORMAT_ND,
        shape=y_shape,
    )
    output_z = PythonGettingStartedAdd(input_x, input_y)
    builder.set_graph_output(output_z, 0)
    return builder.build_and_reset()


def make_tensor(values, dtype, shape):
    return Tensor(
        list(values),
        None,
        dtype,
        Format.FORMAT_ND,
        list(shape),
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
    if output.get_data_type() != DataType.DT_FLOAT:
        raise RuntimeError("{}: expected float32 output".format(label))
    if output.get_format() != Format.FORMAT_ND:
        raise RuntimeError("{}: expected ND output format".format(label))
    actual = output.get_data()
    if len(actual) != NUM_ELEMENTS:
        raise RuntimeError(
            "{}: expected {} elements, got {}".format(label, NUM_ELEMENTS, len(actual))
        )
    for i in range(NUM_ELEMENTS):
        expected = x[i] + y[i]
        value = float(actual[i])
        if value != value or abs(value) == float("inf"):  # NaN / Inf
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
    inputs = [
        make_tensor(x, DataType.DT_FLOAT, [NUM_ELEMENTS]),
        make_tensor(y, DataType.DT_FLOAT, [NUM_ELEMENTS]),
    ]
    outputs = session.run_graph(GRAPH_ID, inputs)
    if len(outputs) != 1:
        raise RuntimeError(
            "{}: expected one output, got {}".format(label, len(outputs))
        )
    check_output(outputs[0], x, y, label)


def run_rejected_case(session, graph_id, label, y_dtype, y_shape, y_values):
    """负例：只有 run 阶段的异常才算预期拒绝。

    构图、加图、输入准备失败直接抛出→自检失败，不得计入预期拒绝；
    拒绝原因以 infer_meta 打印的稳定标记（REJECT=length / REJECT=dtype）为准，
    由 run.sh 分别核对标记、阶段与零下发；本函数校验阶段（run）并上报清理失败。
    """

    graph = build_graph(label, DataType.DT_FLOAT, y_dtype, [NUM_ELEMENTS], y_shape)
    session.add_graph(graph_id, graph)
    try:
        x = [float(i % 17) for i in range(NUM_ELEMENTS)]
        inputs = [
            make_tensor(x, DataType.DT_FLOAT, [NUM_ELEMENTS]),
            make_tensor(y_values, y_dtype, y_shape),
        ]
        try:
            session.run_graph(graph_id, inputs)
        except Exception as error:  # noqa: BLE001 - 仅 run 阶段异常是预期拒绝
            print(
                "{}: rejected at run stage before kernel launch ({}: {})".format(
                    label, type(error).__name__, error
                ),
                flush=True,
            )
            return True
        print(
            "{}: ERROR invalid input metadata was unexpectedly accepted".format(label),
            flush=True,
        )
        return False
    finally:
        try:
            session.remove_graph(graph_id)
        except Exception as error:  # noqa: BLE001 - 清理失败单独报告，不掩盖负例结论
            CLEANUP_FAILURES.append(label)
            print("{}: WARN remove_graph failed: {}".format(label, error), flush=True)


def run_self_checks(session):
    session.add_graph(
        GRAPH_ID,
        build_graph(
            "python_getting_started_add",
            DataType.DT_FLOAT,
            DataType.DT_FLOAT,
            [NUM_ELEMENTS],
            [NUM_ELEMENTS],
        ),
    )
    try:
        run_valid_case(session, 1.0, "first same-graph run")
        run_valid_case(session, -1.0, "second same-graph run")
    finally:
        session.remove_graph(GRAPH_ID)

    ok_reject_length = run_rejected_case(
        session,
        REJECT_LENGTH_GRAPH_ID,
        "reject wrong length",
        DataType.DT_FLOAT,
        [NUM_ELEMENTS - 1],
        [float(i % 7) for i in range(NUM_ELEMENTS - 1)],
    )
    ok_reject_dtype = run_rejected_case(
        session,
        REJECT_DTYPE_GRAPH_ID,
        "reject wrong dtype",
        DataType.DT_INT32,
        [NUM_ELEMENTS],
        [i % 7 for i in range(NUM_ELEMENTS)],
    )
    return ok_reject_length and ok_reject_dtype


def main() -> int:
    options = {
        "ge.exec.deviceId": str(DEVICE_ID),
        "ge.graphRunMode": "1",
        # 强制动态（RT2）执行路径，使 Python execute 回调在每次执行时用真实输入数据运行。
        "ge.exec.static_model_ops_lower_limit": "-1",
    }
    ge_api = GeApi()
    session = None
    ge_initialized = False
    try:
        ge_api.ge_initialize(options)
        ge_initialized = True
        session = Session(options)
        if not run_self_checks(session):
            print("FAIL: negative cases did not behave as expected", flush=True)
            return 1
        if CLEANUP_FAILURES:
            print(
                "FAIL: graph cleanup failed for: {}".format(
                    ", ".join(CLEANUP_FAILURES)
                ),
                flush=True,
            )
            return 1
        print(
            "PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)",
            flush=True,
        )
        return 0
    except Exception as error:  # noqa: BLE001
        print("FAIL: {}".format(error), flush=True)
        traceback.print_exc()
        return 1
    finally:
        session = None
        if ge_initialized:
            ge_api.ge_finalize()


if __name__ == "__main__":
    raise SystemExit(main())
