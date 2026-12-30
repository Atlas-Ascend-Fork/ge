# HostCpu Add 自定义算子 Python 样例

## 样例概述

本样例把自定义算子 `AddCustom` 注册为 Python 双后端实现，并用三个场景验证同一份实现沿不同触发路径的执行：HostCpu 后端直接读写 host 内存完成逐元素相加，有两条触发路径——编译期输入全为常量时被 `ConstantFoldingPass` 调用（场景 1），运行期小 shape 动态图被 `HostcpuEngineUpdatePass` 调度（场景 2）；device 后端通过零拷贝桥接发射 PyPTO kernel，静态大 shape 图走该路径（场景 3）。

| 场景 | 图结构 | 触发条件 | 实际执行 | 时机 |
| --- | --- | --- | --- | --- |
| 1 常量折叠 | `Const(1.0)` + `Const(2.0)` → `AddCustom` | 输入全为常量，`ConstantFoldingPass` 调用 HostCpu 回调计算，并把节点替换为 `Const` | `execute` + `OpBackend.HOST` | 编译期（`add_graph`） |
| 2 Host 运行期调度 | `Sub(x, y)` → `AddCustom` → `Sub(dynamic input)`，动态图、4 元素 | `HostcpuEngineUpdatePass` 命中（动态图 + shape ≤ 8），调度到 HostCpu | `execute` + `OpBackend.HOST` | 运行期（`run_graph`） |
| 3 device 执行 | `Data x` + `Data y` → `AddCustom`，静态图、1024 元素 | 静态大 shape 不触发 Host 调度，走 device 实现 | `execute` + `OpBackend.DEVICE` | 运行期（`run_graph`） |

## 前置依赖

### CANN

- 参考 [安装指导](../../../../../docs/zh/quick_install.md#1-环境准备) 完成 `toolkit` 和 `ops` 包安装。
- 需要 `cmake`、`python3` 和可用的 `pip`。
- 设置环境变量（假设包安装在 `/usr/local/Ascend/`）：
  ```bash
  source /usr/local/Ascend/cann/set_env.sh
  ```
- GE Python 包运行时会加载基于 `pybind11` 的预编译二进制组件（如 `ge.custom_op`、`ge.runtime`）。CANN 包优先提供与当前 Python 版本匹配的产物；若无匹配产物，会自动进入 fallback 编译流程，此时需要当前 Python 环境中已安装 `pybind11`，安装命令为 `python3 -m pip install pybind11`。

### 框架与插件

- device（PyPTO）路径需要 `PyTorch`、`torch_npu`。算子插件在加载时即导入这些依赖，因此三个场景都要求它们可用；`run.sh` 会在运行前预检：
  ```bash
  python3 -c "import torch, torch_npu, pypto, torchair; from torchair.llm_datadist import create_npu_tensors"
  ```

参考：

- [Ascend Extension for PyTorch](https://gitcode.com/Ascend/pytorch)
- [Ascend Extension for PyTorch 昇腾社区说明](https://hiascend.com/document/redirect/Pytorch-index)

- 若导入 `pypto` 时提示缺少 `importlib.metadata`，请使用当前 CANN toolkit 支持且提供该模块的 Python 环境。

## 快速运行

在 `examples/custom_op/host_cpu_ops/host_cpu_add/python` 目录下执行：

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

可通过 `DEVICE_ID`（默认 `0`）选择 NPU。退出码：0 全部通过，1 构建/执行/校验失败，2 前置环境缺失（缺少命令、`ASCEND_HOME_PATH`，或 torch/torch_npu/pypto/torchair 依赖）。运行成功时，终端应打印：

```text
Running scenario: all

=== Scenario1: Constant folding (Const + Const -> AddCustom, folded at compile time) ===
[Python] HostCpu execute for AddCustom
output shape: [1]
output values (first 1): 3.0
[HostCpuAddPython] scenario1 output verification passed

=== Scenario2: HostCpu scheduling (Sub + AddCustom + dynamic Sub) ===
[Python] HostCpu execute for AddCustom
output shape: [4]
output values (first 4): 6.0 8.0 10.0 12.0
[HostCpuAddPython] scenario2 output verification passed

=== Scenario3: Device (Data input + large shape + static graph) ===
[Python] Device execute for AddCustom
output shape: [1024]
output values (first 10): 6.0 8.0 10.0 12.0 14.0 16.0 18.0 20.0 22.0 24.0
[HostCpuAddPython] scenario3 output verification passed
```

## 场景说明

### 场景 1：常量折叠

`src/run.py` 用 `GraphBuilder.create_const_float` 创建两个 1 元素 `Const`（1.0 和 2.0）直接喂给 `AddCustom`。`add_graph` 触发图编译，GE 默认优化级别为 `O3` 且常量折叠默认开启，`ConstantFoldingPass` 发现 `AddCustom` 输入全为常量且注册了 HostCpu 实现，于编译期回调 `execute`（`OpBackend.HOST`）算出 3.0，并把 `AddCustom` 节点替换为 `Const`；`run_graph` 阶段不再执行该算子。

验证点：输出 shape 为 `[1]`、值为 3.0。还可以通过以下方式确认折叠生效。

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

小 shape（4 元素）动态图：输入 `x`、`y` 带 `_host_tensor` 属性，整图设置 `_graph_unknown_flag`，`AddCustom` 前后各接一个 `Sub`，后一个 `Sub` 的另一个输入是动态 shape（`-1`）的 `Data`。`HostcpuEngineUpdatePass` 检测到 `AddCustom` 输入输出 shape 小（4 ≤ 8），通过 `CustomOpFactory` 查到 Python 注册的 HostCpu 实现并回调 `execute`（`OpBackend.HOST`）。

验证点：输出 shape 为 `[4]`，值 `6.0 8.0 10.0 12.0`。按 `x[i] = i + 1`、`y[i] = i + 5`、`dynamic[i] = -y[i]`，输出为 `(x - y) + y - dynamic = x + y`。

### 场景 3：device 执行

静态图 + 大 shape（1024 元素）：`HostcpuEngineUpdatePass` 不触发，`AddCustom` 的 device 实现（`execute` + `OpBackend.DEVICE`）生效，经零拷贝桥接在设备同步保护下发射 PyPTO kernel，kernel 由 `@pypto.jit` 在首次 device 回调时自动编译，编译结果缓存在进程内。

验证点：输出 shape 为 `[1024]`，前 10 个值 `6.0 8.0 … 24.0`（即 `x[i] + y[i]`）。

## 关键文件

```text
host_cpu_add/python
├── CMakeLists.txt         // 构建 custom OPP 注册库和 ES Python 构图接口（gen_esb）
├── run.sh                 // 预检 PyPTO 依赖、构建 ES API 并运行三个场景
├── proto
│   ├── add_custom.h       // AddCustom 的 C++ 构图原型（gen_esb 输入）
│   └── add_custom.cc      // proto 编译单元（OP_PROTO_LIB）
└── src
    ├── pypto_add_kernel.py // @pypto.jit 逐元素相加 kernel（device 共享）
    ├── run.py              // 三个场景的构图与 Session.run_graph
    └── ge
        └── add_custom.py   // AddCustom 原型、infer_meta、HostCpu/device 双 execute 和零拷贝桥接
```

## 实现步骤

`src/ge/add_custom.py` 是三个场景共用的核心：

- `@register_op(op_type="AddCustom")` 注册原型和 `infer_meta`，输出元信息由两个输入的 shape/dtype 校验收敛得到。
- `@register_op_impl(op_type="AddCustom")` 在同一个类中声明两个后端实现：
  - `execute` + `@register_kernel(backend=OpBackend.HOST)`：HostCpu 后端。通过 `get_execute_ctx()` 获取 `HostCpuOpExecutionContext`，用 `malloc_output_tensor` 申请输出，按 `Tensor.addr` 以 `ctypes` 读写 host 内存完成 float32 相加。Python 样例仅支持 float32，C++ 对照样例还支持 float16。场景 1 由 `ConstantFoldingPass` 在编译期调用，场景 2 由 `HostcpuEngineUpdatePass` 调度后在运行期调用，两条路径进入同一个回调。
  - `execute` + `@register_kernel(backend=OpBackend.DEVICE)`：device 后端。通过零拷贝桥接，在设备同步保护下发射 PyPTO kernel。
- `src/run.py` 用两个独立的 GE 生命周期运行三组场景：场景 1 以默认选项初始化（折叠后的图只剩一个 Const，必须走默认静态执行路径）；场景 2/3 以 `ge.exec.static_model_ops_lower_limit=-1` 初始化，使 execute 回调在每次图执行时带真实输入被调用。两组选项互斥，不能共用一个 Session。

## 注意事项

- `run.sh` 会将 `ASCEND_CUSTOM_OPP_PATH` 设置为 `output:src/ge`：前者供 GE 加载 C++ proto，后者供 Python 自定义算子加载器发现插件。
- `run.sh` 会将 `PYTHONPATH` 设置为 ES Python 包目录和 `src`（插件内 `import pypto_add_kernel` 依赖），将 `LD_LIBRARY_PATH` 指向 `build/es_output/lib64`。
- 场景 1 依赖常量折叠开关（GE 默认开启），`[Python] HostCpu execute for AddCustom` 出现在 `add_graph` 阶段，`run_graph` 阶段不再执行该算子。
- 场景 2 依赖动态 shape 和小 shape 传播策略，需保持 `_host_tensor` 和 `_graph_unknown_flag` 属性设置，否则 `AddCustom` 不会被调度到 HostCpu。
- PyPTO kernel 的 shape 注解固定为 1024 元素，场景 3 输入元素个数必须为 1024。
- 场景 1 不能带 `ge.exec.static_model_ops_lower_limit=-1`：该选项使折叠后仅含 Const 的图走 RT2/hybrid 执行器，其 `CopyOutputs` 对 host 侧常量输出执行 `aclrtMemcpy(DEVICE_TO_HOST)` 报 `E19999`；场景 3 则必须带该选项，因此两者分别在不同的 GE 生命周期中运行。
- 场景 3 依赖 `ge.exec.static_model_ops_lower_limit=-1` 强制走 RT2 动态执行路径：PyPTO kernel 只能发射到 torch 当前流、无法汇入 GE 任务流，回调内必须立即执行并以设备级同步保证顺序，因此要求回调在输入数据就绪后触发。若去掉该选项走默认静态下沉路径，device 回调会在任务生成阶段（输入写入前）被调用一次，kernel 计算的是未就绪数据，输出全 0。
- Python 导入顺序要求 `import torch` / `import torch_npu` 在 `import pypto` 之前，否则可能触发 `libc10.so` 静态 TLS 相关报错（`src/ge/add_custom.py` 已按此顺序导入）。
