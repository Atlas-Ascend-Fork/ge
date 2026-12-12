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
"""Python 执行期辅流 Add 自定义算子：register_op / infer_meta / execute。

与 C++ 入口 ``eager_attached_stream_add/ge/custom_op.cpp`` 的 ``EagerAttachedStreamAddOp`` 对照：
在 ``execute`` 回调里用 ``get_execute_ctx().request_attached_stream(key)`` 申请框架托管的物理辅流，
用 pyACL event 做主辅流同步，再把 Add kernel 下发到辅流（而不是主流）。

主辅流同步顺序与 C++ 实现一致：

    主流：  [输入搬运] → record(ev_in) → wait(ev_out) → reset(ev_out) → [输出搬运]
    辅流：  wait(ev_in) → reset(ev_in) → kernel → record(ev_out)

数学契约与入门样例相同：两个连续 FP32 ND ``[8192]`` 输入，``z[i] = x[i] + y[i]``。
kernel 由配套 launcher（``../../../basic_examples/getting_started_add/kernel/add.asc`` 预编译出的
``LaunchGettingStartedAdd``，签名 ``(x, y, z, stream)``）下发，路径由 run.sh 经环境变量
``PYTHON_ATTACHED_STREAM_ADD_LAUNCHER`` 传入。
"""

from __future__ import annotations

import ctypes
import os

import acl
from attached_stream_events import check_acl, create_sync_events
from ge.custom_op import get_execute_ctx, register_op, register_op_impl
from ge.graph.types import DataType, Format
from ge.runtime import Tensor, TensorDesc

NUM_ELEMENTS = 8 * 1024
_ELEMENT_BYTES = 4  # FP32
_LAUNCHER_ENV = "PYTHON_ATTACHED_STREAM_ADD_LAUNCHER"
_LAUNCH_SYMBOL = "LaunchGettingStartedAdd"
# 辅流 key：同一模型内相同 key 共享同一条物理辅流（与 C++ 入口的 kAuxStreamKey 同名，便于对照）
AUX_STREAM_KEY = "eager_aux"

# launcher 可以跨回调复用，Tensor、执行上下文和辅流句柄仅在当前回调内使用。
_launcher_fn = None


def _expected_dtype() -> DataType:
    return DataType.DT_FLOAT


def _is_expected_shape(dims) -> bool:
    dims = list(dims)
    return len(dims) == 1 and int(dims[0]) == NUM_ELEMENTS


def _validate_input(name: str, tensor: Tensor) -> None:
    if not _is_expected_shape(tensor.storage_shape.dims) or not _is_expected_shape(
        tensor.origin_shape.dims
    ):
        raise ValueError(
            "PythonAttachedStreamAdd execute expects ND [{}] {} input".format(
                NUM_ELEMENTS, name
            )
        )
    if tensor.data_type != _expected_dtype():
        raise ValueError(
            "PythonAttachedStreamAdd execute expects float32 {} input".format(name)
        )
    if (
        tensor.origin_format != Format.FORMAT_ND
        or tensor.storage_format != Format.FORMAT_ND
    ):
        raise ValueError(
            "PythonAttachedStreamAdd execute expects ND {} input".format(name)
        )
    if tensor.addr == 0 or tensor.size < NUM_ELEMENTS * _ELEMENT_BYTES:
        raise ValueError(
            "PythonAttachedStreamAdd execute got an invalid {} device buffer".format(
                name
            )
        )


def _validate_attached_stream(main_stream: int, aux_stream: int | None) -> None:
    if aux_stream is None or aux_stream == 0:
        raise RuntimeError(
            "request_attached_stream({!r}) returned None".format(AUX_STREAM_KEY)
        )
    if aux_stream == main_stream:
        raise RuntimeError(
            "attached stream {!r} is identical to the main stream".format(
                AUX_STREAM_KEY
            )
        )


def _load_launcher():
    global _launcher_fn
    if _launcher_fn is not None:
        return _launcher_fn
    launcher_path = os.environ.get(_LAUNCHER_ENV)
    if not launcher_path:
        raise RuntimeError(
            "{} is not set; run this sample through run.sh".format(_LAUNCHER_ENV)
        )
    if not os.path.isfile(launcher_path):
        raise RuntimeError("launcher not found: {}".format(launcher_path))
    library = ctypes.CDLL(launcher_path)
    fn = getattr(library, _LAUNCH_SYMBOL)
    fn.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p]
    fn.restype = None
    _launcher_fn = fn
    return _launcher_fn


def _sync_main_to_aux(main_stream: int, aux_stream: int, ev_in: int) -> None:
    """主流在输入搬运后录制 ev_in，辅流等待后在同一条流上 reset。"""

    check_acl(
        acl.rt.record_event(ev_in, main_stream), "acl.rt.record_event(ev_in, main)"
    )
    check_acl(
        acl.rt.stream_wait_event(aux_stream, ev_in),
        "acl.rt.stream_wait_event(aux, ev_in)",
    )
    check_acl(acl.rt.reset_event(ev_in, aux_stream), "acl.rt.reset_event(ev_in, aux)")


def _sync_aux_to_main(main_stream: int, aux_stream: int, ev_out: int) -> None:
    """辅流录制 ev_out（kernel 之后）；主流等待 ev_out 并在同一条流上 reset，保证输出搬运在 kernel 之后。"""

    check_acl(
        acl.rt.record_event(ev_out, aux_stream), "acl.rt.record_event(ev_out, aux)"
    )
    check_acl(
        acl.rt.stream_wait_event(main_stream, ev_out),
        "acl.rt.stream_wait_event(main, ev_out)",
    )
    check_acl(
        acl.rt.reset_event(ev_out, main_stream), "acl.rt.reset_event(ev_out, main)"
    )


@register_op(op_type="PythonAttachedStreamAdd", output_names=["z"])
def python_attached_stream_add_infer_meta(x: TensorDesc, y: TensorDesc) -> TensorDesc:
    """声明原型并推导输出：两个 FP32 ND [8192] 输入，输出同形状同 dtype。"""

    if not _is_expected_shape(x.shape.origin_shape.dims) or not _is_expected_shape(
        y.shape.origin_shape.dims
    ):
        raise ValueError(
            "PythonAttachedStreamAdd expects ND [{}] inputs".format(NUM_ELEMENTS)
        )
    if x.data_type != _expected_dtype() or y.data_type != _expected_dtype():
        raise ValueError("PythonAttachedStreamAdd expects float32 inputs")
    return TensorDesc([NUM_ELEMENTS], _expected_dtype())


@register_op_impl(op_type="PythonAttachedStreamAdd")
class PythonAttachedStreamAdd:
    """申请框架托管的辅流，在辅流上下发预编译 Add kernel。"""

    def execute(self, x: Tensor, y: Tensor) -> None:
        _validate_input("x", x)
        _validate_input("y", y)

        ctx = get_execute_ctx()
        z = ctx.malloc_output_tensor(0, x.shape, x.format, _expected_dtype())
        main_stream = ctx.get_stream()

        # 按 key 申请框架托管的辅流，flags=0 使用默认建流方式。
        aux_stream = ctx.request_attached_stream(AUX_STREAM_KEY, 0)
        _validate_attached_stream(main_stream, aux_stream)

        launch = _load_launcher()
        ev_in, ev_out = create_sync_events()
        _sync_main_to_aux(main_stream, aux_stream, ev_in)
        launch(x.addr, y.addr, z.addr, aux_stream)
        _sync_aux_to_main(main_stream, aux_stream, ev_out)

        print(
            "PYTHON_ATTACHED_STREAM_EXECUTE_LAUNCHED=1 key={} main={} aux={}".format(
                AUX_STREAM_KEY, main_stream, aux_stream
            ),
            flush=True,
        )
        return None


print("PYTHON_ATTACHED_STREAM_MODULE_LOADED=1", flush=True)
