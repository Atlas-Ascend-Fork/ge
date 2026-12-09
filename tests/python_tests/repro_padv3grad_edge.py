#!/usr/bin/env python3
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
"""Reproduce the custom AICPU fallback packaging regression on Ascend."""

import argparse
import os

import numpy as np


def run_graph(ms, args, dy):
    from mindspore.ops.operations._grad_ops import PadV3Grad

    class Net(ms.nn.Cell):
        def __init__(self):
            super().__init__()
            self.first = PadV3Grad(mode="edge")
            self.second = PadV3Grad(mode="edge")
            self.mixed = args.mixed

        def construct(self, x, y):
            first = self.first(x, (1, 2, 0, 2))
            if self.mixed:
                return first, self.second(y, (1, 2, 0, 2))
            return first

    net = Net()
    if args.dynamic:
        net.set_inputs(
            ms.Tensor(shape=[None, 1, None, None], dtype=ms.float32),
            ms.Tensor(shape=[None, 1, None, None], dtype=ms.float64),
        )
    result = net(ms.Tensor(dy), ms.Tensor(dy.astype(np.float64)))
    return result if args.mixed else (result,)


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--device-id", type=int, default=int(os.getenv("DEVICE_ID", "0"))
    )
    parser.add_argument(
        "--reference-only",
        action="store_true",
        help="check NumPy reference without MindSpore",
    )
    parser.add_argument("--graph", action="store_true")
    parser.add_argument(
        "--mixed", action="store_true", help="add a float64 custom AICPU node"
    )
    parser.add_argument(
        "--dynamic", action="store_true", help="compile with dynamic input shapes"
    )
    args = parser.parse_args()
    if (args.mixed or args.dynamic) and not args.graph:
        parser.error("--mixed and --dynamic require --graph")
    return args


def main():
    args = parse_args()
    dy = np.ones((2, 1, 5, 5), dtype=np.float32)
    expected = np.array([[[[2, 3], [2, 3], [6, 9]]]] * 2, dtype=np.float32)
    reference = np.zeros((2, 1, 3, 2), dtype=np.float32)
    for h in range(5):
        for w in range(5):
            reference[:, :, min(h, 2), min(max(w - 1, 0), 1)] += dy[:, :, h, w]
    np.testing.assert_array_equal(reference, expected)
    if args.reference_only:
        print("PASS: NumPy reference, sum=", reference.sum())
        return

    import mindspore as ms
    from mindspore.ops.operations._grad_ops import PadV3Grad

    ms.set_context(
        mode=ms.GRAPH_MODE if args.graph else ms.PYNATIVE_MODE,
        jit_config={"jit_level": "O2" if args.graph else "O0"},
    )
    ms.set_device("Ascend", args.device_id)
    print("MindSpore:", ms.__version__, "device:", args.device_id, flush=True)
    print("ENABLE_RUNTIME_V2:", os.getenv("ENABLE_RUNTIME_V2"), flush=True)
    outputs = (
        run_graph(ms, args, dy)
        if args.graph
        else (PadV3Grad(mode="edge")(ms.Tensor(dy), (1, 2, 0, 2)),)
    )
    for output in outputs:
        result = output.asnumpy()
        np.testing.assert_array_equal(result, expected)
        assert float(result.sum()) == float(dy.sum()) == 50.0
        print("dx:", result)
    print("PASS: PadV3Grad(edge), sum=50")


if __name__ == "__main__":
    main()
