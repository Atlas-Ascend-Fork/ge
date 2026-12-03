# Python 执行期辅流 Add 入门样例

## 样例概述

- 构图入口：`GE Python`（GraphBuilder + Python Session）
- 算子编程语言：`Ascend C`（预编译 launcher）+ `Python`（原型推导与执行回调）
- 编译方式：`REG_OP 原型库、gen_esb ES wrapper、launcher 分别构建`（kernel 源码复用[入门样例](../../../basic_examples/getting_started_add/kernel/add.asc)）
- 核心链路：`execute 回调 → request_attached_stream 申请辅流 → pyACL event 主辅同步 → launcher 在辅流上下发 kernel`
- 与其他 sample 的区别：本目录 [C++ 入口](../README.md)的 Python 对照。C++ 用 `EagerOpExecutionContext::RequestAttachedStream` + `aclrtCreateEventWithFlag`，Python 用 `get_execute_ctx().request_attached_stream` + `acl.rt.create_event_with_flag`，同步顺序逐行对应。对照入门样例的 `execute`，本例多出的是"把下发位置从主流改到辅流，并用 event 保证主流在 kernel 完成后才消费输出"。

算子接收两个连续的 ND float32 张量，形状均为 `[8192]`，计算 `z[i] = x[i] + y[i]`，与入门样例共用同一数学契约和 kernel。

[English](README_en.md)

## 适用场景

- 想以 Python 学习执行期辅流：在 `execute` 里按 key 申请框架托管的物理辅流，让 kernel 跑在辅流上。
- 想理解主辅流同步：辅流与主流并发启动，执行顺序必须由算子用 event 保证。
- 想和 [C++ 辅流样例](../README.md)逐项对照同一套机制在两种语言里的写法。

## 前置依赖

### CANN

- 已正确安装并配置 CANN 环境，例如执行过 `source ${ASCEND_HOME_PATH}/set_env.sh`。
- 当前环境具备 `ACL`、`GE`、`Graph`、`Ascend C` 相关头文件与库，支持 GE Python 自定义算子（`register_op`、`register_op_impl`、Eager `execute`、`request_attached_stream`）、`gen_esb` 和 ASC CMake 工具链。
- 参考 [安装指导](../../../../../../docs/zh/quick_install.md) 完成 toolkit 和 ops 包安装。
- 运行期 `execute` 回调依赖 CANN 自带的 `acl` Python 包（pyACL）的 event 接口。

### 框架与插件

- 本样例不依赖 PyTorch、TorchAir、TensorFlow 或 PyPTO。

### 环境变量

- `ASCEND_HOME_PATH`
- `DEVICE_ID`（可选，默认 `0`）、`ASCENDC_NPU_ARCH`（可选，默认 `dav-2201`）
- `ASCEND_CUSTOM_OPP_PATH` 会在 `run.sh` 中自动追加 OPP 根目录与 Python plugin 目录
- `PYTHON_ATTACHED_STREAM_ADD_LAUNCHER` 由 `run.sh` 自动设置为 launcher 共享库路径

### 额外依赖

- Linux、昇腾设备和配套驱动
- `cmake`（>= 3.16）、支持 C++17 的 `g++`、Python 3

## 快速运行

在 `examples/custom_op/npu_ops/attached_stream/eager_attached_stream_add/python` 目录下执行：

```bash
source ${ASCEND_HOME_PATH}/set_env.sh
bash run.sh
```

全部通过时打印 `PASS: 2 cases (first run, second run)` 并退出 0；构建、执行或校验失败退出 1，已确认缺少运行前置条件退出 2。运行日志保存在 `build/online_python.log`。

## 代码路径

1. [算子原型](proto/add_custom.h)通过 `REG_OP` 定义输入 `x`/`y`、输出 `z`，作为 OPP 交付件供 GE 装载，并作为 `gen_esb` 生成 ES 构图 API 的输入。
2. [Python 实现](src/ge/attached_stream_add.py)用 `@register_op` 声明 `infer_meta`；用 `@register_op_impl` 注册 `execute`：校验输入、`malloc_output_tensor` 申请输出、`request_attached_stream("eager_aux", 0)` 申请辅流，然后按与 C++ 相同的顺序做主辅同步，最后调用 launcher 把 kernel 下发到辅流。
3. [Ascend C kernel 与 launcher](../../../basic_examples/getting_started_add/kernel/add.asc)与入门样例共用，导出 `LaunchGettingStartedAdd(x, y, z, stream)`；本例把 `stream` 参数换成辅流，同一份 launcher 就在辅流上下发。
4. [运行脚本](run.sh)构建 OPP 原型库、ES wrapper 和 launcher，然后运行 [Session 自检](src/run.py)并核对日志证据。

## 主辅流同步顺序

本样例的输入和输出 Shape 均固定为 `[8192]`，由 GE 按默认配置选择执行路径。静态下沉时，`execute` 在模型加载阶段录制下列任务，两次 `Session.run_graph()` 都会重放这些任务。驱动在卸载图并关闭会话后释放 event。

```text
主流：  [输入搬运(Identity)] → record(ev_in)  → wait(ev_out) → reset(ev_out) → [输出搬运]
辅流：  wait(ev_in) → reset(ev_in) → add kernel → record(ev_out)
```

- `record(ev_in, 主流)` → `stream_wait_event(辅流, ev_in)`：kernel 在输入搬运完成后执行。
- `record(ev_out, 辅流)` → `stream_wait_event(主流, ev_out)`：输出搬运在 kernel 完成后执行。
- `reset` 排在同一条等待流的 `wait` 之后。
- 样例使用 `ACL_EVENT_SYNC | ACL_EVENT_CAPTURE_STREAM_PROGRESS | ACL_EVENT_TIME_LINE`（`0xB`），与 C++ 入口的 event flag 一致。源码按 `acl_rt.h` 中的数值拼接。

## 结果与范围

| 用例 | 判定 |
|---|---|
| 首次运行、再次运行 | 同一张图连续执行两组数据，检查输出个数、形状和全部 8192 个元素。 |
| 辅流下发证据 | 日志中至少有一条 `PYTHON_ATTACHED_STREAM_EXECUTE_LAUNCHED=1 key=eager_aux main=<主流> aux=<辅流>`，且每条的 `aux` 不等于 `main`。 |

本样例使用固定长度、dtype 和布局，面向 GE 入图学习，与入门样例共用同一数学契约和 kernel 约束。同 key 复用、不同 key 隔离等接口语义由单元测试覆盖（`tests/ge/ut/ge/graph/pyge_tests/python_custom_op_test.py`）。编译期申报辅流数量见本目录 C++ 入口的 `EagerAttachedStreamAddOp`。

## 目录结构

```text
eager_attached_stream_add/python
├── CMakeLists.txt                        # OPP 原型库、ES wrapper、预编译 Add launcher（源码 ../../../basic_examples/getting_started_add/kernel/add.asc）
├── run.sh                                # 构建并运行两项自检（同图两次运行）
├── proto/add_custom.h                    # REG_OP 原型
├── proto/add_custom.cc                   # gen_esb 输入（仅包含原型头）
├── python/es_custom/__init__.py          # ES 生成包的入口模板
├── src/attached_stream_events.py        # 算子与驱动共用的 event 创建和释放
├── src/ge/attached_stream_add.py  # register_op(infer_meta) + register_op_impl(execute，含辅流申请与 event 同步)
└── src/run.py                            # 在线 Session 构图与两项自检
```
