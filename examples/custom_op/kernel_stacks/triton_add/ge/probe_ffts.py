#!/usr/bin/env python3
# -----------------------------------------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# -----------------------------------------------------------------------------------------------------------
"""判定当前环境编译出的 npubin 是否启用 FFTS 调度（README 步骤 0 的脚本化版本）。

输出单行 "1"（需要 ffts_addr）或 "0"（不需要）；无法判定时输出 "unknown" 并以 1 退出，不默认为 False。
判定逻辑与 triton-ascend 生成 launcher、以及编译 npubin 时决定是否关闭 FFTS 的逻辑一致：
is_ffts_supported(arch) and not force_disable_ffts(arch)，其中 arch 取自编译目标。
"""

import sys


def main() -> int:
    try:
        import torch  # noqa: F401
        import torch_npu  # noqa: F401  # npu_utils.so 链接 libtorch_npu.so，必须先加载
        from triton.backends.ascend.utils import force_disable_ffts, is_ffts_supported

        try:
            # 优先取真实编译目标，与 triton-ascend 生成 launcher 时的判据一致
            from triton.backends.ascend.driver import NPUUtils

            arch = NPUUtils().get_arch()
        except Exception as e:  # noqa: BLE001 - 露出真实原因，不静默退回已废弃接口
            print("NPUUtils failed:", e, file=sys.stderr)
            from triton.backends.ascend.utils import get_ascend_arch_from_env

            arch = get_ascend_arch_from_env()
        if not arch:
            print("arch = <empty>: cannot determine", file=sys.stderr)
            print("unknown")
            return 1
        try:
            disabled = force_disable_ffts(arch)
        except TypeError:
            disabled = force_disable_ffts()  # 兼容旧版无参签名
        print("arch =", arch, file=sys.stderr)
        print("1" if (is_ffts_supported(arch) and not disabled) else "0")
        return 0
    except Exception as e:  # noqa: BLE001
        print("probe failed:", e, file=sys.stderr)
        print("unknown")
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
