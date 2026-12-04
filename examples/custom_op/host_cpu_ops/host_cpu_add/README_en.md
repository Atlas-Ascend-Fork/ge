# HostCpu Add Custom Op Samples

This directory is organized by language, with independent C++ and Python implementations. Both share the same op contract — an `AddCustom` that registers both HostCPU and Device backends — and cover three scenarios: constant folding (compile-time HostCpu callback), runtime Host scheduling, and Device execution.

- [cpp](./cpp/README_en.md): C++ ES graph construction; `AddCustom` implements both `HostCpuExecuteOp` and `EagerExecuteOp` (RTC-compiled Ascend C kernel), verifying compile-time constant folding, runtime Host scheduling, and Device execution in turn.
- [python](./python/README_en.md): Python decorators register the dual-backend `AddCustom` (HostCpu callback + PyPTO kernel) and verify the same three scenarios.
