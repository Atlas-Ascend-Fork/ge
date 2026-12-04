# Eager 自定义算子辅流申请与资源申报端到端样例

本样例构建一张包含 `EagerAttachedStreamAddOp` 的图。算子在 `ResourceUsageReporter::DeclareResourceUsage` 中申报 `eager_aux`，随后在 `Execute` 中用同一个 key 申请框架托管的辅流并下发 Add kernel。 辅流申请也有 [Python 入口](python/README.md)。

## 样例概述

- 构图入口：`GE`
- 算子编程语言：`Ascend C`（RTC 运行时编译）

## 核心链路

1. `Session::CompileGraph` 调用 `DeclareResourceUsage` 申报 `eager_aux`。
2. 通过 `Session::GetCompiledGraphSummary` 获取编译摘要，调用 `GetStreamNum` 读取包含已申报辅流的整图流数，并断言其等于预期值 3：流分配器为本图分配的逻辑流数 2 + 申报的辅流 key 数 1（Ascend 910B3 / CANN 9.3.0 上板观测），不符时样例判为失败。
3. `Session::LoadGraph` 调用 `Execute`，申请 `eager_aux`，用 event 同步主辅流，并将 kernel 下发到辅流。
4. `Session::ExecuteGraphWithStreamAsync` 重放两轮，每轮更换输入并逐元素校验 `z = x + y`。

每次下沉为该节点创建独立的一对 event。两轮重放使用该模型已录制的同步任务，驱动在图和会话卸载后统一销毁 event。

## 前置依赖

- 安装带 Ascend C RTC 工具链的 CANN Toolkit，并准备匹配的驱动和可用 NPU。
- 安装 CMake 3.14 或更高版本和支持 C++17 的编译器。

## 快速运行

```bash
source ${ASCEND_HOME_PATH}/set_env.sh
bash run.sh
```

运行成功时，日志包含以下内容。

```text
[INFO] [ResourceUsage] DeclareResourceUsage reported key: eager_aux
[INFO] [StreamNum] GetStreamNum=3 expected=3 (2 logic streams + 1 reported attached stream key)
[INFO] [AttachedStream] kernel launched on attached stream 0x..., blocks=8
[INFO] [round 1] precision check passed (8192 elements)
[INFO] [round 2] precision check passed (8192 elements)
[INFO] ========== Eager AttachedStream + ResourceUsage Online E2E: ALL PASS ==========
```

`run.sh` 同时核对日志中的 `GetStreamNum=3 expected=3`；驱动在流数不符时以非 0 退出码结束。

可用 `DEVICE_ID` 指定设备。

## 关键文件

| 文件 | 说明 |
|------|------|
| `ge/custom_op.cpp` | 实现辅流申报、申请和 kernel 下发。 |
| `ge/add_custom.h` | 注册算子原型（`REG_OP`）。 |
| `session_run/main.cc` | 构建单张图并校验两轮重放结果，断言编译摘要的流数等于预期值。 |
| `python/` | 辅流申请部分的 Python 入口（`request_attached_stream` + pyACL event），见[Python README](python/README.md) |
| `add_custom_kernel/add_custom.asc` | Ascend C Add kernel 源码 |
| `ge/utils/rtc_kernel_loader.cpp` | RTC 编译和加载 kernel |

## 算子规格

| 项目 | 内容 |
|------|------|
| 算子类型 | `EagerAttachedStreamAddOp` |
| 输入 | `x`, `y` |
| 输出 | `z` |
| shape | `[8192]` float32 |
| kernel | `add_custom`（RTC 编译，block 1024） |
| 辅流 key | `"eager_aux"` |
