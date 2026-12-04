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
"""Python 入门 Add 自定义算子：register_op / infer_meta / execute。

与 C++ 入门样例 getting_started_add 共用同一份数学契约：
两个连续 FP32 ND ``[8192]`` 输入，输出 ``z[i] = x[i] + y[i]``。

- ``infer_meta`` 通过 ``@register_op`` 声明原型并推导输出描述；
- ``execute`` 通过 ``@register_op_impl`` 注册，在执行期取得上下文、申请输出，
  并经配套 launcher（两语言共用的 ``../kernel/add.asc`` 预编译出的
  ``LaunchGettingStartedAdd``，与 C++ 入口同一符号）在框架 stream 上下发
  固定长度 Add kernel。

launcher 的绝对路径由 run.sh 通过环境变量 ``PYTHON_GETTING_STARTED_ADD_LAUNCHER``
传入；读者无需安装 PyPTO 或前端框架。
"""

from __future__ import annotations

import ctypes
import os

from ge.custom_op import get_execute_ctx, register_op, register_op_impl
from ge.graph.types import DataType, Format
from ge.runtime import Tensor, TensorDesc

NUM_ELEMENTS = 8 * 1024
_ELEMENT_BYTES = 4  # FP32
_LAUNCHER_ENV = "PYTHON_GETTING_STARTED_ADD_LAUNCHER"
_LAUNCH_SYMBOL = "LaunchGettingStartedAdd"

# execute 回调只借用框架对象：Tensor 与执行上下文都不得跨回调保存，
# 因此 launcher 只在首次执行时按环境变量的绝对路径加载一次并缓存函数指针。
_launcher_fn = None


def _expected_dtype() -> DataType:
    return DataType.DT_FLOAT


def _is_expected_shape(dims) -> bool:
    dims = list(dims)
    return len(dims) == 1 and int(dims[0]) == NUM_ELEMENTS


def _validate_inputs(x: Tensor, y: Tensor) -> None:
    if not _is_expected_shape(x.storage_shape.dims) or not _is_expected_shape(
        y.storage_shape.dims
    ):
        raise ValueError(
            "PythonGettingStartedAdd execute expects ND [{}] inputs".format(
                NUM_ELEMENTS
            )
        )
    # 与 C++ 入口的 IsExpectedInput 对齐：origin/storage 描述一致、格式 ND、地址非空、
    # 可读字节容量足够，才允许下发固定长度 kernel。
    if not _is_expected_shape(x.origin_shape.dims) or not _is_expected_shape(
        y.origin_shape.dims
    ):
        raise ValueError(
            "PythonGettingStartedAdd execute expects ND [{}] origin shape inputs".format(
                NUM_ELEMENTS
            )
        )
    if x.data_type != _expected_dtype() or y.data_type != _expected_dtype():
        raise ValueError("PythonGettingStartedAdd execute expects float32 inputs")
    if (
        x.origin_format != Format.FORMAT_ND
        or y.origin_format != Format.FORMAT_ND
        or x.storage_format != Format.FORMAT_ND
        or y.storage_format != Format.FORMAT_ND
    ):
        raise ValueError("PythonGettingStartedAdd execute expects ND inputs")
    if x.addr == 0 or y.addr == 0:
        raise ValueError("PythonGettingStartedAdd execute got a null input address")
    required_bytes = NUM_ELEMENTS * _ELEMENT_BYTES
    if x.size < required_bytes or y.size < required_bytes:
        raise ValueError(
            "PythonGettingStartedAdd execute input capacity too small: {} < {}, {} < {}".format(
                x.size, required_bytes, y.size, required_bytes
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


@register_op(op_type="PythonGettingStartedAdd", output_names=["z"])
def python_getting_started_add_infer_meta(x: TensorDesc, y: TensorDesc) -> TensorDesc:
    """声明原型并推导输出：两个 FP32 ND [8192] 输入，输出同形状同 dtype。

    输入名取自函数参数（x、y），输出名由 output_names 指定（z）；
    两者都必须与 C++ REG_OP 原型（proto/getting_started_add.h）的
    INPUT/OUTPUT 名一致，否则 GE 在 IR 定义恢复阶段拒绝该算子。
    """

    if not _is_expected_shape(x.shape.origin_shape.dims) or not _is_expected_shape(
        y.shape.origin_shape.dims
    ):
        # 稳定拒绝标记：供 run.sh 把错误长度负例的拒绝原因与其它异常区分开。
        print(
            "PYTHON_GETTING_STARTED_ADD_REJECT=length inputs={} {}".format(
                list(x.shape.origin_shape.dims), list(y.shape.origin_shape.dims)
            ),
            flush=True,
        )
        raise ValueError(
            "PythonGettingStartedAdd expects ND [{}] inputs".format(NUM_ELEMENTS)
        )
    if x.data_type != _expected_dtype() or y.data_type != _expected_dtype():
        # 稳定拒绝标记：供 run.sh 把错误 dtype 负例的拒绝原因与其它异常区分开。
        print(
            "PYTHON_GETTING_STARTED_ADD_REJECT=dtype inputs={} {}".format(
                x.data_type, y.data_type
            ),
            flush=True,
        )
        raise ValueError("PythonGettingStartedAdd expects float32 inputs")
    return TensorDesc([NUM_ELEMENTS], _expected_dtype())


@register_op_impl(op_type="PythonGettingStartedAdd")
class PythonGettingStartedAdd:
    """申请输出并在框架 stream 上下发预编译 Add kernel。"""

    def execute(self, x: Tensor, y: Tensor) -> None:
        _validate_inputs(x, y)

        launch = _load_launcher()
        ctx = get_execute_ctx()
        z = ctx.malloc_output_tensor(0, x.shape, x.format, _expected_dtype())
        print(
            "PYTHON_GETTING_STARTED_ADD_EXECUTE_LAUNCHED=1",
            "[PythonGettingStartedAdd] Execute: launch precompiled Ascend C Add",
            flush=True,
        )
        launch(x.addr, y.addr, z.addr, ctx.get_stream())
        return None
