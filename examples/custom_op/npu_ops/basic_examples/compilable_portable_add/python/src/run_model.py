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

"""离线入口的执行步骤：独立 pyacl 进程加载 OM，用两组数据执行并逐元素校验全部 8192 个输出。

框架在加载期从 OM 内嵌源码恢复 Python 算子并调用 deserialize 恢复 binary。
V1 下沉路径在加载期调用 Python execute 录制任务，此后每次 acl.mdl.execute 重放已录制的任务。
本进程只通过 OPP 根目录加载交付件，算子源码和 binary 由 OM 提供。
"""

import logging
import os
import sys
from contextlib import ExitStack
from pathlib import Path

import acl
import numpy as np

NUM_ELEMENTS = 8192
TENSOR_BYTES = NUM_ELEMENTS * np.dtype(np.float32).itemsize
TOLERANCE = 1e-6

# pyacl 不导出 aclDataType / aclFormat 枚举，按 acl_base.h 取值。
ACL_FLOAT = 0
ACL_FORMAT_ND = 2
ACL_FORMAT_NCHW = 0
# V1 下沉路径的 OM 对一维张量标格式为 ACL_FORMAT_NCHW（一维下与 ND 等价），两者都接受。
ACCEPTED_FORMATS = (ACL_FORMAT_ND, ACL_FORMAT_NCHW)

ACL_MEM_MALLOC_NORMAL_ONLY = 2
ACL_MEMCPY_HOST_TO_DEVICE = 1
ACL_MEMCPY_DEVICE_TO_HOST = 2

logging.basicConfig(level=logging.INFO, format="%(message)s")
_LOGGER = logging.getLogger(__name__)


def check_ret(action, ret):
    if ret != 0:
        raise RuntimeError("{} failed, error code {}".format(action, ret))


def check_tensor(desc, index, is_input):
    """Refuse to touch the data unless the OM tensor is FP32 [8192] ND/NCHW of 32768 bytes."""

    get_dims = acl.mdl.get_input_dims if is_input else acl.mdl.get_output_dims
    get_dtype = (
        acl.mdl.get_input_data_type if is_input else acl.mdl.get_output_data_type
    )
    get_format = acl.mdl.get_input_format if is_input else acl.mdl.get_output_format
    get_size = (
        acl.mdl.get_input_size_by_index
        if is_input
        else acl.mdl.get_output_size_by_index
    )
    dims, ret = get_dims(desc, index)
    check_ret("get_dims", ret)
    shape = tuple(dims["dims"][: dims["dimCount"]])
    dtype = get_dtype(desc, index)
    fmt = get_format(desc, index)
    size = get_size(desc, index)
    if (
        shape != (NUM_ELEMENTS,)
        or dtype != ACL_FLOAT
        or fmt not in ACCEPTED_FORMATS
        or size != TENSOR_BYTES
    ):
        raise RuntimeError(
            "{}[{}]: expected FP32 [{}] (ND or NCHW), {} bytes; got shape {}, dtype {}, format {}, bytes {}".format(
                "input" if is_input else "output",
                index,
                NUM_ELEMENTS,
                TENSOR_BYTES,
                shape,
                dtype,
                fmt,
                size,
            )
        )


def make_dataset(stack, count):
    """Create a dataset owning `count` device buffers; on exit destroy buffers, free memory, then the dataset."""

    dataset = acl.mdl.create_dataset()
    stack.callback(acl.mdl.destroy_dataset, dataset)
    device_ptrs = []
    for _ in range(count):
        device_ptr, ret = acl.rt.malloc(TENSOR_BYTES, ACL_MEM_MALLOC_NORMAL_ONLY)
        check_ret("acl.rt.malloc", ret)
        stack.callback(acl.rt.free, device_ptr)
        data_buffer = acl.create_data_buffer(device_ptr, TENSOR_BYTES)
        if data_buffer is None:
            raise RuntimeError("acl.create_data_buffer failed")
        stack.callback(acl.destroy_data_buffer, data_buffer)
        _, ret = acl.mdl.add_dataset_buffer(dataset, data_buffer)
        check_ret("acl.mdl.add_dataset_buffer", ret)
        device_ptrs.append(device_ptr)
    return dataset, device_ptrs


def run_case(model_id, inputs, outputs, device_ptrs, host_ptr, sign, label):
    """Upload one input pair, poison the output, execute, and compare every element with the host reference."""

    x_dev, y_dev, z_dev = device_ptrs
    index = np.arange(NUM_ELEMENTS, dtype=np.int64)
    x = (sign * (index % 17)).astype(np.float32)
    y = (index % 7).astype(np.float32)
    # Poison the output so unwritten elements cannot pass, even when the expected value is zero.
    check_ret(
        "copy x to device",
        acl.rt.memcpy(
            x_dev,
            TENSOR_BYTES,
            acl.util.bytes_to_ptr(x.tobytes()),
            TENSOR_BYTES,
            ACL_MEMCPY_HOST_TO_DEVICE,
        ),
    )
    check_ret(
        "copy y to device",
        acl.rt.memcpy(
            y_dev,
            TENSOR_BYTES,
            acl.util.bytes_to_ptr(y.tobytes()),
            TENSOR_BYTES,
            ACL_MEMCPY_HOST_TO_DEVICE,
        ),
    )
    check_ret(
        "initialize device output",
        acl.rt.memset(z_dev, TENSOR_BYTES, 0xFF, TENSOR_BYTES),
    )
    check_ret("acl.mdl.execute", acl.mdl.execute(model_id, inputs, outputs))
    check_ret(
        "copy output to host",
        acl.rt.memcpy(
            host_ptr, TENSOR_BYTES, z_dev, TENSOR_BYTES, ACL_MEMCPY_DEVICE_TO_HOST
        ),
    )
    z = np.frombuffer(acl.util.ptr_to_bytes(host_ptr, TENSOR_BYTES), dtype=np.float32)
    expected = x + y
    ok = np.isfinite(z) & (np.abs(z - expected) <= TOLERANCE * (1.0 + np.abs(expected)))
    if not ok.all():
        first = int(np.flatnonzero(~ok)[0])
        raise RuntimeError(
            "{}: output[{}] expected {}, got {}".format(
                label, first, expected[first], z[first]
            )
        )
    _LOGGER.info(
        "%s: checked all %d output elements against host reference", label, NUM_ELEMENTS
    )


def main():
    if len(sys.argv) != 2:
        _LOGGER.error("Usage: python3 run_model.py <model_path>")
        return 1
    model_path = Path(sys.argv[1])
    device_id = int(os.environ.get("DEVICE_ID", "0"))

    with ExitStack() as stack:
        check_ret("acl.init", acl.init())
        stack.callback(acl.finalize)
        check_ret("acl.rt.set_device", acl.rt.set_device(device_id))
        stack.callback(acl.rt.reset_device, device_id)
        model_id, ret = acl.mdl.load_from_file(str(model_path))
        check_ret("acl.mdl.load_from_file", ret)
        stack.callback(acl.mdl.unload, model_id)

        desc = acl.mdl.create_desc()
        stack.callback(acl.mdl.destroy_desc, desc)
        check_ret("acl.mdl.get_desc", acl.mdl.get_desc(desc, model_id))
        num_inputs = acl.mdl.get_num_inputs(desc)
        num_outputs = acl.mdl.get_num_outputs(desc)
        if num_inputs != 2 or num_outputs != 1:
            raise RuntimeError(
                "expected 2 inputs and 1 output, got {} inputs and {} outputs".format(
                    num_inputs, num_outputs
                )
            )
        check_tensor(desc, 0, is_input=True)
        check_tensor(desc, 1, is_input=True)
        check_tensor(desc, 0, is_input=False)

        inputs, input_ptrs = make_dataset(stack, 2)
        outputs, output_ptrs = make_dataset(stack, 1)
        host_ptr, ret = acl.rt.malloc_host(TENSOR_BYTES)
        check_ret("acl.rt.malloc_host", ret)
        stack.callback(acl.rt.free_host, host_ptr)

        device_ptrs = input_ptrs + output_ptrs
        run_case(model_id, inputs, outputs, device_ptrs, host_ptr, 1.0, "first run")
        run_case(model_id, inputs, outputs, device_ptrs, host_ptr, -1.0, "second run")

    _LOGGER.info("PY_EAGER_OFFLINE_OM=PASS")
    _LOGGER.info("PASS: 2 cases (first run, second run)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
