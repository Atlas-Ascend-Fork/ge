# GE 原生自定义 Add 入门样例

[English](README_en.md)

首次接入 GE 的第一课：用一个 Add 走完算子注册、形状/dtype 推导、执行与结果校验。本目录提供 C++ 与 Python 两个独立运行入口，共用同一数学契约与 kernel 源码：两个输入、一个输出，均为 `[8192]`、`DT_FLOAT`、`FORMAT_ND`，计算 `z[i] = x[i] + y[i]`；自检用例：同图首次/再次运行两组数据全量 8192 元素比对 + 错误长度/dtype 在 kernel 下发前被拒绝。

- [cpp](./cpp/README.md)：C++ 入口。`REG_OP` 原型 + `REG_AUTO_MAPPING_OP` 注册（`ShapeInferOp` / `EagerExecuteOp`），CMake ASC 工具链构建交付件，GE Session 驱动自检。
- [python](./python/README.md)：Python 入口。`@register_op`（`infer_meta`）+ `@register_op_impl`（`execute`），GraphBuilder 构图，`execute` 经 ctypes 调用 launcher 在框架 stream 上下发预编译 kernel。
- [kernel/add.asc](./kernel/add.asc)：两种语言共用的固定长度 Add kernel 源码与 C launcher 接口（`LaunchGettingStartedAdd`），固定 8 block、每 block 1024 元素。

在任一入口目录执行 `bash run.sh` 即完成构建、安装与自检；成功打印 `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` 并退出 0，构建/执行/校验失败退出 1，前置环境缺失退出 2。
