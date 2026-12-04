# GE 原生自定义 Add 入门样例

## 样例概述

- 构图入口：`GE`（进程内 C++ 构图 + `Session::RunGraph`）
- 算子编程语言：`Ascend C`
- 编译方式：`.asc` 与 `.cpp` 同 target 编译（kernel 源码位于专题顶层 `../kernel/add.asc`，与 Python 入口共用）
- 模型下沉能力：`不涉及`
- 核心链路：`Ascend C kernel 与 host 侧 custom op 同库编译 -> GE 交付件 -> 进程内构图 -> Session::RunGraph`
- 与其他 sample 的区别：本样例是 GE 入门第一课：用固定 shape 的 Add 走通“算子注册 - 形状/dtype 推导 - 执行 - 校验”的最小闭环，与 [Python 对照入口](../python/README.md)共用同一 kernel 源码与数学契约；输出 shape 不依赖输入值，也不涉及在线编译与模型下沉。

本样例用 GE Session 运行 `GettingStartedAddCustom`。算子接收两个连续的 ND float32 张量，形状均为 `[8192]`，计算 `z[i] = x[i] + y[i]`。Ascend C kernel（[../kernel/add.asc](../kernel/add.asc)）在构建阶段编译，与 [Python 对照入口](../python/README.md)共用同一份 kernel 源码。

[English](README_en.md)

## 适用场景

- 想以最小成本学习 GE 原生自定义算子开发：`REG_OP` 原型、`REG_AUTO_MAPPING_OP` 注册、`ShapeInferOp` 推导与 `EagerExecuteOp` 执行。
- 想了解 GE Session 进程内构图、执行 `RunGraph` 并校验输出的完整流程。
- 想要 C++/Python 双语言对照学习同一算子。

## 前置依赖

### CANN

- 已正确安装并配置 CANN 环境，例如执行过 `source ${ASCEND_HOME_PATH}/set_env.sh`。
- 当前环境具备 `ACL`、`GE`、`Graph`、`Ascend C` 相关头文件与库，支持 `ShapeInferOp`、`EagerExecuteOp` 和 ASC CMake 工具链。
- 参考 [安装指导](../../../../../../docs/zh/quick_install.md) 完成 toolkit 和 ops 包安装。

### 框架与插件

- 本样例不依赖 PyTorch、TensorFlow 或 TorchAir。

### 环境变量

- `ASCEND_HOME_PATH`
- `DEVICE_ID`（可选，默认 `0`）、`ASCENDC_NPU_ARCH`（可选，默认 `dav-2201`，可按产品形态覆盖）
- `ASCEND_CUSTOM_OPP_PATH` 会在 `run.sh` 中自动追加为当前 sample 的 `output/`

### 额外依赖

- Linux、昇腾设备和配套驱动
- `cmake`（>= 3.16）、支持 C++17 的 `g++`

## 快速运行

在 `examples/custom_op/npu_ops/basic_examples/getting_started_add/cpp` 目录下执行：

```bash
source ${ASCEND_HOME_PATH}/set_env.sh
bash run.sh
```

全部通过时打印 `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` 并退出 0；构建、执行或校验失败退出 1，已确认缺少运行前置条件退出 2。

## 代码路径

1. [算子原型](ge/getting_started_add.h)通过 `REG_OP` 定义输入、输出和 dtype。
2. [算子实现](ge/custom_op.cpp)通过 `REG_AUTO_MAPPING_OP` 注册。GE 调用 `ShapeInferOp` 推导输出形状和 dtype，并在执行时调用 `EagerExecuteOp` 分配输出，使用框架传入的 stream 下发 kernel。
3. [Ascend C kernel](../kernel/add.asc)在 CMake 构建阶段编译为交付件的一部分。它复用 [RTC 专题](../../compilable_portable_add/cpp/ge/add_custom_kernel.cpp)的 Add 计算逻辑，固定下发 8 个 block，每个 block 处理 1024 个元素。
4. [运行脚本](run.sh)将实现库安装到 `output/op_graph/lib/linux/<arch>/`，将算子原型头文件安装到 `output/op_graph/include/`，并在运行进程中将 `output/` 加入 `ASCEND_CUSTOM_OPP_PATH`。[Session 程序](session_run/main.cc)构建 `Data + Data → GettingStartedAddCustom` 并执行自检。

## 结果与范围

| 用例 | 判定 |
|---|---|
| 首次运行、再次运行 | 同一张图连续执行两组数据，检查输出个数、形状、dtype、格式、有效字节数和全部 8192 个元素。 |
| 拒绝错误长度、拒绝错误 dtype | 为其中一个输入提供错误长度或 dtype，在加图或编译阶段按预期被拒绝。 |

说明：两个负例均在推导阶段即被拦截，不会进入 `Execute`。`Execute` 内的 `IsExpectedInput` 入参校验是与 Python 入口对齐的第二道防线，本样例的负例不覆盖该分支。

全部通过时打印 `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` 并退出 0。构建、执行或校验失败时退出 1，已确认缺少运行前置条件时退出 2。

本样例使用固定长度、dtype 和布局，面向 GE 入图学习。可继续阅读[值依赖 shape 样例](../../../shape_inference/value_dependent_shape_concat_v2/README.md)、[数据依赖 shape 样例](../../../shape_inference/data_dependent_shape_where_like/README.md)或[编译与 OM 交付专题](../../compilable_portable_add/README.md)。
