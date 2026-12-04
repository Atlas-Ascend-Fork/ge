# Python 原生自定义 Add 入门样例

## 样例概述

- 构图入口：`GE Python`（GraphBuilder + Python Session）
- 算子编程语言：`Ascend C`（预编译 launcher）+ `Python`（原型推导与执行回调）
- 编译方式：`REG_OP 原型库、gen_esb ES wrapper、.asc launcher 分别构建`（kernel 源码位于专题顶层 `../kernel/add.asc`，与 C++ 入口共用）
- 模型下沉能力：`不涉及`
- 核心链路：`REG_OP 原型 + Python register_op/register_op_impl -> ES wrapper 与 launcher .so -> GraphBuilder 构图 -> Session.run_graph -> execute 经 ctypes 下发预编译 kernel`
- 与其他 sample 的区别：与 [C++ 入口](../cpp/README.md)同课程的 Python 对照（共用 kernel 源码与数学契约）：教学 `@register_op` 的 `infer_meta` 与 `@register_op_impl` 的 `execute`，对照 C++ 的 `ShapeInferOp`/`EagerExecuteOp`；与 [Python 在线编译样例](../../compilable_portable_add/python/README.md) 不同，不涉及在线编译（BiSheng）与 pyACL 下发。

本样例用 GE Python Session 运行 `PythonGettingStartedAdd`，是 [C++ 入门 Add 样例](../cpp/README.md)的 Python 对照入口。算子接收两个连续的 ND float32 张量，形状均为 `[8192]`，计算 `z[i] = x[i] + y[i]`。原型与推导由 Python `@register_op` / `infer_meta` 声明，执行由 `@register_op_impl` 的 `execute` 回调实现，通过配套 launcher 下发预编译 Ascend C Add kernel。

[English](README_en.md)

## 适用场景

- 想以最小成本学习 GE Python 自定义算子开发流程：`register_op`（`infer_meta`）原型推导与 `register_op_impl`（`execute`）执行回调。
- 想了解 Python 侧 GraphBuilder 构图、`Session.run_graph` 执行与 kernel 下发方式（ctypes 加载预编译 launcher，在框架 stream 上下发）。
- 想要 C++/Python 双语言对照学习同一算子。

## 前置依赖

### CANN

- 已正确安装并配置 CANN 环境，例如执行过 `source ${ASCEND_HOME_PATH}/set_env.sh`。
- 当前环境具备 `ACL`、`GE`、`Graph`、`Ascend C` 相关头文件与库，支持 GE Python 自定义算子（`register_op`、`register_op_impl`、Eager `execute`）、`gen_esb` 和 ASC CMake 工具链。
- 参考 [安装指导](../../../../../../docs/zh/quick_install.md) 完成 toolkit 和 ops 包安装。

### 框架与插件

- 本样例不依赖 PyTorch、TorchAir、TensorFlow 或 PyPTO。

### 环境变量

- `ASCEND_HOME_PATH`
- `DEVICE_ID`（可选，默认 `0`）、`ASCENDC_NPU_ARCH`（可选，默认 `dav-2201`）
- `ASCEND_CUSTOM_OPP_PATH` 会在 `run.sh` 中自动追加 OPP 根目录与 Python plugin 目录
- `PYTHON_GETTING_STARTED_ADD_LAUNCHER` 由 `run.sh` 自动设置为 launcher 共享库路径，供插件 `execute` 经 ctypes 加载

### 额外依赖

- Linux、昇腾设备和配套驱动
- `cmake`（>= 3.16）、支持 C++17 的 `g++`、Python 3

### 为什么 Python 入口仍需要 C++ 工具链

Python 入口的 `infer_meta` / `execute` 确实全由 Python 编写，但算子原型（`REG_OP`）与 ES 构图 wrapper 仍需要编译：

- 算子原型以 C++ 头文件 [`proto/getting_started_add.h`](proto/getting_started_add.h) 的 `REG_OP` 定义，编译为 OPP 原型库 `libcust_opapi.so` 供 GE 装载。Python 侧 `@register_op` 的输入/输出名必须与 `REG_OP` 一致，否则 GE 在 IR 定义恢复阶段拒绝该算子。
- ES 构图 API（`es_custom` 包）由 CANN 的 `gen_esb` 工具从上述原型库生成，而非手写。

因此“不需要写 C++”不等于“不需要 C++ 工具链”。原型与 ES API 的纯 Python 化是后续阶段目标，当前版本请按上述流程编译。

## 快速运行

在 `examples/custom_op/npu_ops/basic_examples/getting_started_add/python` 目录下执行：

```bash
source ${ASCEND_HOME_PATH}/set_env.sh
bash run.sh
```

全部通过时打印 `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` 并退出 0；构建、执行或校验失败退出 1，已确认缺少运行前置条件退出 2。运行日志保存在 `build/online_python.log`。

## 代码路径

1. [算子原型](proto/getting_started_add.h)通过 `REG_OP` 定义输入、输出和 dtype，作为 OPP 交付件供 GE 装载，并作为 `gen_esb` 生成 ES 构图 API 的输入。
2. [Python 实现](src/ge/getting_started_add.py)用 `@register_op(op_type="PythonGettingStartedAdd")` 声明 `infer_meta`，检查两个输入均为 ND `[8192]` float32 并推导输出描述；用 `@register_op_impl` 注册 `execute`，在执行期校验输入、经 `get_execute_ctx().malloc_output_tensor` 申请输出，再用 launcher 在框架 stream 上下发 kernel。
3. [Ascend C kernel 与 launcher](../kernel/add.asc)位于专题顶层 `kernel/`，与 [C++ 入口](../cpp/README.md)共用同一份源码；本入口的 CMake 在构建阶段将其编译为 `libpython_getting_started_add_launcher.so`，导出 C 接口 `LaunchGettingStartedAdd`（与 C++ 入口同一符号），固定下发 8 个 block、每个 block 处理 1024 个元素，复用 [RTC 专题](../../compilable_portable_add/cpp/ge/add_custom_kernel.cpp)的 Add 计算逻辑。Python `execute` 经 `ctypes` 加载该 launcher。
4. [运行脚本](run.sh)构建 OPP 原型库、ES wrapper 和 launcher，把 OPP 根目录与 Python plugin 目录一起加入 `ASCEND_CUSTOM_OPP_PATH`，把 launcher 路径经 `PYTHON_GETTING_STARTED_ADD_LAUNCHER` 传给插件，然后运行 [Session 程序](src/run.py)。

## 结果与范围

| 用例 | 判定 |
|---|---|
| 首次运行、再次运行 | 同一张图连续执行两组数据，检查输出个数、形状、dtype、格式和全部 8192 个元素。 |
| 拒绝错误长度、拒绝错误 dtype | 为其中一个输入提供错误长度或 dtype，在首次 `run_graph` 的图构建阶段被 `infer_meta` 拒绝，绝不下发 kernel；构图/加图/输入准备失败不算预期拒绝，直接判自检失败。 |

说明：两个负例均在 `infer_meta` 阶段即被拦截，不会进入 `execute`。`execute` 内的入参校验（shape、dtype、ND 格式、地址非空、容量）是与 C++ 入口 `IsExpectedInput` 对齐的第二道防线，本样例的负例不覆盖该分支。

`run.sh` 额外校验：错误长度/dtype 负例的拒绝原因由 `infer_meta` 的稳定标记给出（`PYTHON_GETTING_STARTED_ADD_REJECT=length` / `=dtype`），且驱动确认拒绝发生在 run 阶段（`rejected at run stage`）；意外放行（`unexpectedly accepted`）与图清理失败（`WARN remove_graph failed`）不得出现。`execute` 下发次数取决于 GE 执行路径（当前动态图路径每次运行进入回调），仅作信息输出，不作失败判定。全部通过时打印 `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` 并退出 0；构建、执行或校验失败退出 1，已确认缺少运行前置条件退出 2。运行日志保存在 `build/online_python.log`。本样例使用固定长度、dtype 和布局，面向 GE 入图学习，与 C++ 入口共用同一数学契约和 kernel 约束（不覆盖广播、任意长度、尾块、多 dtype、非 ND、空输入）。可继续阅读[值依赖 shape 样例](../../../shape_inference/value_dependent_shape_concat_v2/README.md)、[数据依赖 shape 样例](../../../shape_inference/data_dependent_shape_where_like/README.md)或 [Python 编译与 OM 交付专题](../../compilable_portable_add/python/README.md)。

## 目录结构

```text
getting_started_add/python
├── CMakeLists.txt                        # OPP 原型库、ES wrapper、预编译 Add launcher（源码 ../kernel/add.asc）
├── run.sh                                # 构建并运行四项自检（同图两次运行 + 两个拒绝负例）
├── proto/getting_started_add.h     # REG_OP 原型
├── proto/getting_started_add.cc    # gen_esb 输入（仅包含原型头）
├── python/es_custom/__init__.py          # ES 生成包的入口模板
├── src/ge/getting_started_add.py         # register_op(infer_meta) + register_op_impl(execute)
└── src/run.py                            # 在线 Session 构图与四项自检
```

kernel 源码不在本目录：与 C++ 入口共用专题顶层的 [../kernel/add.asc](../kernel/add.asc)。
