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
"""Python Eager 编译型 Add 自定义算子：infer_meta / compile / execute / serialize / deserialize。

与 C++ 样例 ``compilable_portable_add/cpp/ge/custom_op.cpp`` 的接口逐项对应，不复用声明式
（``declare_launch_args``）链路：

======================  ==========================================  ======================================
C++ 接口                Python 回调                                 作用
======================  ==========================================  ======================================
``ShapeInferOp``        ``@register_op`` + ``infer_meta``            原型与输出描述推导
``CompilableOp::Compile``  ``compile(x, y, z)``                      图编译期调用 BiSheng 编译 kernel
``EagerExecuteOp::Execute`` ``execute(x, y)``                        运行期加载 binary 并经 pyACL 下发
``PortableOp::Serialize``   ``serialize() -> bytes``                 编译产物随 OM 保存
``PortableOp::Deserialize`` ``deserialize(data)``                    另一进程加载 OM 时恢复编译产物
======================  ==========================================  ======================================

数学契约与入门样例一致：两个连续 FP32 ND ``[8192]`` 输入，输出 ``z[i] = x[i] + y[i]``。
"""

from __future__ import annotations

import ctypes
import hashlib
import os
import subprocess
import threading
from pathlib import Path

from ge.custom_op import (
    get_compile_platform_info,
    get_execute_ctx,
    register_op,
    register_op_impl,
)
from ge.graph.types import DataType
from ge.runtime import Tensor, TensorDesc

NUM_ELEMENTS = 8 * 1024
_KERNEL_NAME = "add_custom"
_KERNEL_BLOCK_SIZE = 1024
_BLOCK_COUNT = NUM_ELEMENTS // _KERNEL_BLOCK_SIZE
_KERNEL_SOURCE = Path(__file__).resolve().parents[2] / "kernel" / "add_custom.asc"


def _expected_dtype() -> DataType:
    return DataType.DT_FLOAT


def _is_expected_shape(dims) -> bool:
    dims = list(dims)
    return len(dims) == 1 and int(dims[0]) == NUM_ELEMENTS


def _normalise_npu_arch(value) -> str:
    arch = str(value).strip()
    if arch.startswith("dav-"):
        arch = arch[4:]
    if not arch.isdigit():
        raise ValueError(
            "NpuArch must be a numeric architecture, got {!r}".format(value)
        )
    return arch


def _find_ascendc_include(ascend_home: str) -> Path:
    root = Path(ascend_home)
    for candidate in (
        root / "asc" / "include",
        root / "aarch64-linux" / "asc" / "include",
        root / "x86_64-linux" / "asc" / "include",
    ):
        if candidate.is_dir():
            return candidate
    raise FileNotFoundError(
        "Ascend C include directory not found under: {}".format(root)
    )


def _build_dir() -> Path:
    configured = os.environ.get("PYTHON_EAGER_COMPILABLE_ADD_BUILD_DIR")
    output_dir = (
        Path(configured)
        if configured
        else Path(os.environ.get("TMPDIR", "/tmp"))
        / "python_eager_compilable_portable_add"
    )
    output_dir.mkdir(parents=True, exist_ok=True)
    return output_dir


def _compile_kernel_source(soc_version: str, npu_arch: str) -> bytes:
    """调用 BiSheng 编译 Ascend C 源码并返回 device binary（对应 C++ 的 aclrtcCompileProg 路径）。"""

    if not _KERNEL_SOURCE.is_file():
        raise FileNotFoundError("kernel source not found: {}".format(_KERNEL_SOURCE))
    ascend_home = os.environ.get("ASCEND_HOME_PATH")
    if not ascend_home:
        raise RuntimeError("ASCEND_HOME_PATH is required to locate Ascend C headers")
    ascendc_include = _find_ascendc_include(ascend_home)
    output_dir = _build_dir()
    # 文件缓存键：源码 + 头文件路径 + 目标平台；任一变化都会触发重新编译。
    digest = hashlib.sha256(
        b"\0".join(
            (
                str(_KERNEL_SOURCE).encode("utf-8"),
                str(ascendc_include).encode("utf-8"),
                npu_arch.encode("utf-8"),
                soc_version.encode("utf-8"),
                _KERNEL_SOURCE.read_bytes(),
            )
        )
    ).hexdigest()[:16]
    host_object = output_dir / "add_custom_{}.host.o".format(digest)
    device_binary = output_dir / "add_custom_{}.aicore.o".format(digest)
    if not device_binary.is_file() or device_binary.stat().st_size == 0:
        subprocess.run(
            [
                "bisheng",
                "-c",
                str(_KERNEL_SOURCE),
                "-o",
                str(host_object),
                "--npu-arch=dav-{}".format(npu_arch),
                "-I{}".format(ascendc_include),
            ],
            check=True,
        )
        subprocess.run(
            [
                "llvm-objcopy",
                "-O",
                "binary",
                "--only-section=.aicore_binary",
                str(host_object),
                str(device_binary),
            ],
            check=True,
        )
    kernel_bin = device_binary.read_bytes()
    if not kernel_bin:
        raise RuntimeError("empty Ascend C kernel binary: {}".format(device_binary))
    return bytes(kernel_bin)


def _check_acl(ret: int, action: str) -> None:
    if ret != 0:
        raise RuntimeError("{} failed, aclError {}".format(action, ret))


def _launch_kernel(
    kernel_bin: bytes, x_addr: int, y_addr: int, z_addr: int, stream: int
) -> None:
    """经 pyACL 加载 binary 并下发，对应 C++ Execute 中 aclrtBinaryLoadFromData → aclrtLaunchKernelWithHostArgs。"""

    import acl  # CANN 自带 pyACL；仅运行期 execute 回调需要

    # binary 落到一段稳定的 Host 内存，再按地址交给 Runtime 解析。
    kernel_buf = ctypes.create_string_buffer(kernel_bin, len(kernel_bin))
    bin_handle, ret = acl.rt.binary_load_from_data(
        ctypes.addressof(kernel_buf), len(kernel_bin), []
    )
    _check_acl(ret, "acl.rt.binary_load_from_data")
    try:
        func_handle, ret = acl.rt.binary_get_function(bin_handle, _KERNEL_NAME)
        _check_acl(ret, "acl.rt.binary_get_function({})".format(_KERNEL_NAME))
        # 三个 8 字节地址连续排布，即 kernel 的 (x, y, z) 入参。
        args = (ctypes.c_uint64 * 3)(x_addr, y_addr, z_addr)
        ret = acl.rt.launch_kernel_with_host_args(
            func_handle,
            _BLOCK_COUNT,
            stream,
            [],
            ctypes.addressof(args),
            ctypes.sizeof(args),
            [],
            0,
        )
        _check_acl(ret, "acl.rt.launch_kernel_with_host_args")
    finally:
        _check_acl(acl.rt.binary_unload(bin_handle), "acl.rt.binary_unload")


@register_op(op_type="PythonEagerCompilableAddCustom", output_names=["z"])
def python_eager_compilable_add_infer_meta(x: TensorDesc, y: TensorDesc) -> TensorDesc:
    """声明原型并推导输出：两个 FP32 ND [8192] 输入，输出同形状同 dtype（对应 C++ InferShape/InferDataType）。

    输入名取自函数参数（x、y），输出名由 output_names 指定（z），与 REG_OP 原型保持一致。
    """

    if not _is_expected_shape(x.shape.origin_shape.dims) or not _is_expected_shape(
        y.shape.origin_shape.dims
    ):
        raise ValueError(
            "PythonEagerCompilableAddCustom expects ND [{}] inputs".format(NUM_ELEMENTS)
        )
    if x.data_type != _expected_dtype() or y.data_type != _expected_dtype():
        raise ValueError("PythonEagerCompilableAddCustom expects float32 inputs")
    return TensorDesc([NUM_ELEMENTS], _expected_dtype())


@register_op_impl(op_type="PythonEagerCompilableAddCustom")
class PythonEagerCompilableAddCustom:
    """接口与 C++ ``AddCustom`` 逐项对应的 Python 实现。

    ``compile`` 只在图编译期运行一次并缓存 binary；``execute`` 每次运行都从缓存取出 binary
    经 pyACL 下发；``serialize``/``deserialize`` 让 binary 随 OM 保存并在另一进程恢复。
    """

    def __init__(self) -> None:
        self._kernel_bin: bytes | None = None
        self._lock = threading.Lock()

    def compile(self, x: Tensor, y: Tensor, z: Tensor) -> None:
        """图编译期回调（对应 ``CompilableOp::Compile``）：编译 kernel 并保存 binary。"""

        if not _is_expected_shape(x.storage_shape.dims) or not _is_expected_shape(
            y.storage_shape.dims
        ):
            raise ValueError(
                "compile requires two FP32 ND [{}] inputs".format(NUM_ELEMENTS)
            )
        with self._lock:
            if self._kernel_bin is not None:
                return None
            platform_info = get_compile_platform_info()
            npu_arch = _normalise_npu_arch(
                platform_info.get_platform_resource("version", "NpuArch")
            )
            soc_version = str(platform_info.get_soc_version()).strip()
            self._kernel_bin = _compile_kernel_source(soc_version, npu_arch)
            print(
                "PY_EAGER_COMPILE_DONE=1 soc={} arch={} bytes={}".format(
                    soc_version, npu_arch, len(self._kernel_bin)
                ),
                flush=True,
            )
        return None

    def execute(self, x: Tensor, y: Tensor) -> None:
        """运行期回调（对应 ``EagerExecuteOp::Execute``）：申请输出并用缓存的 binary 下发。"""

        if self._kernel_bin is None:
            raise RuntimeError(
                "execute requires a compiled or deserialized kernel binary"
            )
        # 校验只覆盖 shape 与 dtype（编译期已由 infer_meta 保证），不校验 format/size/addr：
        # 离线 OM 走 V1 下沉路径时，模型加载期 DistributeEagerOp 会以占位描述调一次 Execute 录制任务，
        # 此时 format/size/addr 均未填，运行期重放才用真实值。与 C++ 版加载期可通过的 HasExpectedDesc 对齐。
        for name, tensor in (("x", x), ("y", y)):
            if not _is_expected_shape(
                tensor.storage_shape.dims
            ) or not _is_expected_shape(tensor.origin_shape.dims):
                raise ValueError(
                    "execute expects ND [{}] {} input".format(NUM_ELEMENTS, name)
                )
            if tensor.data_type != _expected_dtype():
                raise ValueError("execute expects float32 {} input".format(name))
        ctx = get_execute_ctx()
        z = ctx.malloc_output_tensor(0, x.shape, x.format, _expected_dtype())
        _launch_kernel(self._kernel_bin, x.addr, y.addr, z.addr, ctx.get_stream())
        print("PY_EAGER_EXECUTE_LAUNCHED=1 blocks={}".format(_BLOCK_COUNT), flush=True)
        return None

    def serialize(self) -> bytes:
        """对应 ``PortableOp::Serialize``：把算子管理的编译产物交给 GE 随 OM 保存。"""

        if self._kernel_bin is None:
            raise RuntimeError("cannot serialize an empty kernel binary")
        print(
            "PY_EAGER_SERIALIZE_DONE=1 bytes={}".format(len(self._kernel_bin)),
            flush=True,
        )
        return self._kernel_bin

    def deserialize(self, data: bytes) -> None:
        """对应 ``PortableOp::Deserialize``：另一进程加载 OM 时恢复编译产物。"""

        if not data:
            raise RuntimeError("cannot deserialize an empty kernel binary")
        self._kernel_bin = bytes(data)
        print(
            "PY_EAGER_DESERIALIZE_DONE=1 bytes={}".format(len(self._kernel_bin)),
            flush=True,
        )
        return None


print("PY_EAGER_MODULE_LOADED=1", flush=True)
