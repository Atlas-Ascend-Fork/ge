# HostCpu Add 自定义算子样例

## 样例概述

本样例将 `AddCustom` 实现为**同时注册 Device 与 HostCPU 两个后端的完整自定义算子**，并用三个场景验证同一份算子实现在不同触发条件下的执行路径：

- 通过 `REG_OP(AddCustom)` 注册自有算子类型；
- HostCPU 后端（`HostCpuExecuteOp`）在 host 侧完成 float/float16 向量加法。它有两条触发路径：编译期输入全为常量时被 `ConstantFoldingPass` 调用（场景 1），运行期小 shape 动态图被 `HostcpuEngineUpdatePass` 调度（场景 2）；
- Device 后端（`EagerExecuteOp`）在首次执行时用 RTC 动态编译 Ascend C kernel（`add_custom.asc`）并在 NPU 上下发（场景 3）。

| 场景 | 图结构 | 触发条件 | 实际执行 | 时机 |
| --- | --- | --- | --- | --- |
| 1 常量折叠 | `Const(1.0)` + `Const(2.0)` → `AddCustom` | 输入全为常量，`ConstantFoldingPass` 调用 HostCpu 后端计算，并把节点替换为 `Const` | `HostCpuExecuteOp::Execute` | 编译期（`AddGraph`） |
| 2 Host 运行期调度 | `Sub(x, y)` → `AddCustom` → `Sub(dynamic input)`，动态图、4 元素 | `HostcpuEngineUpdatePass` 命中（动态图 + shape ≤ 8），调度到 HostCPU | `HostCpuExecuteOp::Execute` | 运行期（`RunGraph`） |
| 3 Device 执行 | `Data x` + `Data y` → `AddCustom`，静态图、1024 元素 | 静态大 shape 不触发 Host 调度，走 Device 后端 | `EagerExecuteOp::Execute` | 运行期（`RunGraph`） |

## 前置依赖

- 参考[安装指导](../../../../../docs/zh/quick_install.md)完成 `toolkit` 和 `ops` 包安装。
- 设置环境变量（假设包安装在 `/usr/local/Ascend/`）：
  ```bash
  source /usr/local/Ascend/cann/set_env.sh
  ```

## 快速运行

在 `examples/custom_op/host_cpu_ops/host_cpu_add/cpp` 目录下执行：

```bash
bash run.sh
```

默认运行三个场景。也可通过 `--scenario` 参数指定单个场景：

```bash
bash run.sh --scenario=fold     # 仅运行场景1
bash run.sh --scenario=host     # 仅运行场景2
bash run.sh --scenario=device   # 仅运行场景3
bash run.sh --scenario=all      # 运行三个场景（默认）
```

脚本会完成 configure、build、install。运行成功时，终端应打印：

```text
Running scenario: all

=== Scenario1: Constant folding (Const + Const -> AddCustom, folded at compile time) ===
[ShapeInferOp] InferDataType for AddCustom
[ShapeInferOp] InferShape for AddCustom
[HostCpuExecuteOp] Execute for AddCustom
output shape: [1]
output values (first 1): 3

=== Scenario2: HostCpu scheduling (Sub + AddCustom + dynamic Sub) ===
[ShapeInferOp] InferDataType for AddCustom
[ShapeInferOp] InferShape for AddCustom
[ShapeInferOp] InferShape for AddCustom
[HostCpuExecuteOp] Execute for AddCustom
output shape: [4]
output values (first 4): 6 8 10 12

=== Scenario3: Device (Data input + large shape + static graph) ===
[ShapeInferOp] InferDataType for AddCustom
[ShapeInferOp] InferShape for AddCustom
[EagerExecuteOp] Execute for AddCustom
output shape: [1024]
output values (first 10): 6 8 10 12 14 16 18 20 22 24
```

场景 2 的 `InferShape` 日志次数随 GE 执行路径变化，以上为一次运行的示例。

## 场景说明

### 场景 1：常量折叠

`session_run/main.cc` 用 `EsGraphBuilder::CreateConst` 创建两个 1 元素 `Const`（1.0 和 2.0）直接喂给 `AddCustom`。`AddGraph` 触发图编译，GE 默认优化级别为 `O3` 且常量折叠默认开启，`ConstantFoldingPass` 发现 `AddCustom` 输入全为常量且注册了 HostCpu 后端，于编译期调用 `HostCpuExecuteOp::Execute` 算出 3.0，并把 `AddCustom` 节点替换为 `Const`；`RunGraph` 阶段不再执行该算子。

验证点：输出 shape 为 `[1]`、值为 3。还可以通过以下方式确认折叠生效。

开启 dump 图：

```bash
export DUMP_GE_GRAPH=2
```

打开 `ge_onnx_*_AfterInfershape.pbtxt`，图中应不再包含 `AddCustom` 节点（已被折叠为 `Const`）。

或者打开日志：

```bash
export ASCEND_SLOG_PRINT_TO_STDOUT=1
export ASCEND_GLOBAL_LOG_LEVEL=0
```

在日志中搜索 `Constant folding computation for node`，可看到 `return code: 0` 表示计算成功。

### 场景 2：Host 运行期调度

小 shape（4 元素）动态图：输入 `x`、`y` 带 `_host_tensor` 属性，整图设置 `_graph_unknown_flag`，`AddCustom` 前后各接一个 `Sub`，后一个 `Sub` 的另一个输入是动态 shape（`-1`）的 `Data`。`HostcpuEngineUpdatePass` 检测到 `AddCustom` 同时注册了 HostCPU 与 Device 后端、图是动态图且输入输出 shape 小（4 ≤ 8），将其调度到 HostCPU，`RunGraph` 时回调 `HostCpuExecuteOp::Execute`。

验证点：输出 shape 为 `[4]`，值 `6 8 10 12`。按 `x[i] = i + 1`、`y[i] = i + 5`、`dynamic[i] = -y[i]`，输出为 `(x - y) + y - dynamic = x + y`。

### 场景 3：Device 执行

静态图 + 大 shape（1024 元素）：`HostcpuEngineUpdatePass` 不触发，`AddCustom` 走 Device 后端 `EagerExecuteOp::Execute`。首次执行时 `RtcKernelLoader` 按当前设备 arch 动态编译并加载 `add_custom.asc`，`MallocReadOnlyDevArgs` 分配 device 侧 args 后用 `aclrtLaunchKernelV2` 下发；后续执行复用已加载的 kernel 句柄。

验证点：输出 shape 为 `[1024]`，前 10 个值 `6 8 10 … 24`（即 `x[i] + y[i]`）。

## 关键文件

```text
host_cpu_add/cpp
├── CMakeLists.txt
├── run.sh
├── add_custom_kernel
│   ├── add_custom.asc            // Ascend C 向量加 kernel 源码，运行时 RTC 编译
│   └── add_custom_kernel.h       // kernel 名与 block size 常量
├── ge
│   ├── add_custom_ir.h           // REG_OP(AddCustom) 算子 IR 定义
│   ├── add_custom_ir.cc          // op proto 库，供 add_es_library 生成 ES wrapper
│   ├── custom_op.cpp             // Device / HostCPU 双后端实现与注册
│   └── utils
│       ├── rtc_kernel_loader.h   // RTC kernel 加载器（编译 + binary 加载）
│       ├── rtc_kernel_loader.cpp
│       └── log.h
└── session_run
    └── main.cc                   // 三个场景的 ES 构图（es::AddCustom）与 Session::RunGraph
```

## 实现步骤

`ge/custom_op.cpp` 中 `AddCustom` 的实现是三个场景共用的核心：

- `REG_OP(AddCustom)` 注册自有算子类型，输入输出为 `x`/`y`/`z`，支持 `DT_FLOAT` 与 `DT_FLOAT16`。
- 构建时通过 `add_es_library`（基于 `add_custom_op_proto`）生成 `es_custom` 包装库，`session_run` 沿用 ES 风格以 `es::AddCustom` 构图。
- `HostCpuExecuteOp::Execute`（HostCPU 后端）：在 host 侧完成 float/float16 向量加法。场景 1 由 `ConstantFoldingPass` 在编译期调用，场景 2 由 `HostcpuEngineUpdatePass` 调度后在运行期调用，两条路径进入同一个回调。
- `EagerExecuteOp::Execute`（Device 后端）：首次执行时经 `RtcKernelLoader` 按当前设备 arch 动态编译并加载 `add_custom.asc`，随后 `MallocReadOnlyDevArgs` 分配 device 侧 args，用 `aclrtLaunchKernelV2` 下发 kernel；后续执行复用已加载的 kernel 句柄。
- `ShapeInferOp` 将输出 shape 和 dtype 设为与输入一致（拷贝语义）。
- 通过 `REG_OP_BACKEND(AddCustom, "AddCustom", OpBackend::kDevice)` 与 `REG_OP_BACKEND(AddCustom, "AddCustom", OpBackend::kHostCPU)` 同时注册两个后端。

## 注意事项

- `run.sh` 会将 `output/` 追加到 `ASCEND_CUSTOM_OPP_PATH`，`add_custom.asc` 被安装到 `libcust_opapi.so` 同目录，供 RTC loader 运行时读取。
- 场景 1 依赖常量折叠开关（GE 默认开启），`[HostCpuExecuteOp] Execute for AddCustom` 出现在 `AddGraph` 阶段，`RunGraph` 阶段不再执行该算子。
