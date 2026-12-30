# 自定义算子入图样例

[English](./README_en.md)

## 从这里开始

| 用 C++ 开始 | 用 Python 开始 |
| --- | --- |
| [GE 原生 Add（C++）](./npu_ops/basic_examples/getting_started_add/cpp/README.md) · `bash run.sh` | [GE 原生 Add（Python）](./npu_ops/basic_examples/getting_started_add/python/README.md) · `bash run.sh` · 仍需 C++ 工具链编译 REG_OP 原型 |

要先初步了解语言无关自定义算子的接入方式，可以从这个最简单的样例开始，开发者可以根据自己希望使用的语言来选择不同入口，在所选入口目录运行命令。这两种语言都通过 GE Session 运行预编译的 Ascend C kernel。此 Ascend C 算子有两个连续的 `[8192]` FP32 ND 输入，计算 `z[i] = x[i] + y[i]`。样例的自检功能会覆盖同图两次运行的全部 8192 个结果，以及错误长度和 dtype 在下发前被拒绝。

> **Python 入口的工具链说明**：当前 Python 入口的算子原型（`REG_OP`）和 ES 构图 wrapper 仍由 C++ 工具链编译生成（`gen_esb` 从原型库生成 ES API），因此 Python 入口同样需要 `cmake` 和支持 C++17 的 `g++`；纯 Python 化（原型与 ES API 生成免编译）是后续阶段目标。

运行入门样例后，可以继续学习算子 kernel 在线编译、编译产物支持离线序列化与恢复、支持地址刷新和申请辅流资源等进阶功能。如果希望了解输出 Shape 推导功能则可参考[Shape 推导](#shape-推导)章节的两个样例。希望在 Host CPU 上计算的开发者可直接进入 [Host CPU 算子样例](#host-cpu-算子样例)。

## NPU 算子样例

### 基础样例

| 学习目标 | 前置 | 入口与观察点 |
| --- | --- | --- |
| 首个 Add：注册、推导、执行 | 无 | [`getting_started_add`](./npu_ops/basic_examples/getting_started_add/README.md)：从上方选 C++ 或 Python，跟踪预编译 kernel 下发。 |
| 在线编译 | 入门 | 命令式（`Compile` 生成 binary、`Execute` 消费它）：[C++](./npu_ops/basic_examples/compilable_portable_add/cpp/README.md#在线-session-编译与执行推荐先读)（`bash run_online.sh`）用 RTC；[Python](./npu_ops/basic_examples/compilable_portable_add/python/README.md#在线-session-编译与执行推荐先读)（`bash run_online.sh`）用 BiSheng，接口与 C++ 逐项对应。声明式（`compile` 后用 `declare_launch_args` 交给 GE 下发）：[Python：`annotated_args_refresh_add`](./npu_ops/address_refresh/annotated_args_refresh_add/online/python/README.md)（`bash run.sh`）。各入口的输入契约见各自 README。 |
| 编译产物支持离线序列化与恢复 | 在线编译 | [C++](./npu_ops/basic_examples/compilable_portable_add/cpp/README.md#离线-om-序列化与恢复)（`bash run.sh`）：通过 `Serialize` 将在线编译生成的二进制数据保存到离线 OM 模型中，然后在独立 ACL 进程加载离线模型时通过 `Deserialize` 恢复，并用于 kernel下发。[Python](./npu_ops/basic_examples/compilable_portable_add/python/README.md#离线-om-序列化与恢复)（`bash run_offline.sh`）：`serialize`/`deserialize` 与 C++ 逐项对应，同一链路跨进程恢复。 |

### 地址刷新与任务下发

| 学习目标 | 前置 | 入口与观察点 |
| --- | --- | --- |
| 回调式刷新 | 入门 | [`args_refresh_add_custom`](./npu_ops/address_refresh/args_refresh_add_custom/cpp/README.md)（仅 C++）：`MallocReadOnlyDevArgs` 分配参数，`ArgsUpdater::UpdateHostArgs` 更新地址；样例对比有无地址刷新。 |
| 声明式在线刷新 | 在线编译 Add | [`annotated_args_refresh_add` 在线](./npu_ops/address_refresh/annotated_args_refresh_add/README.md)：[C++](./npu_ops/address_refresh/annotated_args_refresh_add/online/cpp/README.md) / [Python](./npu_ops/address_refresh/annotated_args_refresh_add/online/python/README.md) 声明 I/O 地址槽，由 GE 生成任务并刷新地址。 |
| 声明式离线交付 | 声明式在线刷新 | [`annotated_args_refresh_add` 离线](./npu_ops/address_refresh/annotated_args_refresh_add/README.md)：[C++](./npu_ops/address_refresh/annotated_args_refresh_add/offline/cpp/README.md) / [Python](./npu_ops/address_refresh/annotated_args_refresh_add/offline/python/README.md) 由 GE 将声明的下发数据随 OM 保存。此样例展示实现了声明式地址刷新接口的算子如果只用于静态 shape场景，则可以在不实现序列化反序列化能力的情况下支持离线 OM 交付。 |

### 申请辅流

| 学习目标 | 前置 | 入口与观察点 |
| --- | --- | --- |
| 申报和申请辅流 | 入门 Add | [C++](./npu_ops/attached_stream/eager_attached_stream_add/README.md) 和 [Python](./npu_ops/attached_stream/eager_attached_stream_add/python/README.md) 均展示辅流申请、主辅流 event 同步和辅流 kernel 下发。C++ 入口还通过 `DeclareResourceUsage` 在编译期申报同一个辅流 key，并用 `GetStreamNum` 查询整图流数。 |

### Shape 推导

| 学习目标 | 前置 | 入口与观察点 |
| --- | --- | --- |
| 值依赖：执行前读取轴值并重推形状 | 入门 Add | [`value_dependent_shape_concat_v2`](./npu_ops/shape_inference/value_dependent_shape_concat_v2/README.md)（仅 C++，`bash run.sh`）：同图改变运行时轴值，验证负轴及非法轴。 |
| 数据依赖：执行后回写实际形状 | 入门 Add | [`data_dependent_shape_where_like`](./npu_ops/shape_inference/data_dependent_shape_where_like/README.md)（仅 C++，`bash run.sh`）：WhereLike 按上界分配，计算后回写形状和实际字节数。 |

## Host CPU 算子样例

| 学习目标 | 前置 | 入口与观察点 |
| --- | --- | --- |
| Host CPU 算子 | 无 | [`host_cpu_add`](./host_cpu_ops/host_cpu_add/README.md) 的 [C++](./host_cpu_ops/host_cpu_add/cpp/README.md) / [Python](./host_cpu_ops/host_cpu_add/python/README.md) 入口：同一份双后端 `AddCustom` 依次验证编译期常量折叠、运行期 Host 调度和 Device 执行，观察 Host 回调在不同触发条件下的执行时机与结果。 |

## Kernel 技术栈

| 学习目标 | 前置 | 入口与观察点 |
| --- | --- | --- |
| PyPTO算子接入GE | Python 入门 Add | [`pypto_add`](./kernel_stacks/pypto_add/README.md)：GE Python 执行回调接入 JIT 编译的 PyPTO kernel。 |
| Triton算子接入GE | 入门 Add | [`triton_add`](./kernel_stacks/triton_add/README.md)（`bash ge/run_session.sh`）：GE 交付件加载预编译 npubin，Session 直接构图执行，不依赖 TensorFlow。 |
| TileLang算子接入GE | 入门 Add | [`tilelang_add`](./kernel_stacks/tilelang_add/README.md)：C++ `Compile` 回调调 Python 编译器在线编译 `.so`，`Execute` 加载执行。 |

## 前端框架接入

| 学习目标 | 前置 | 入口与观察点 |
| --- | --- | --- |
| 将 PyTorch 节点映射到 GE Add | 入门 Add | [`torchair_ascendc_add`](./frontend_integration/torchair_ascendc_add/README.md)：TorchAir converter 接入 Ascend C Add，对照 eager 与图模式；输入为同设备的两个连续 FP16 ND `[8, 2048]` 张量。 |
| 通过 TensorFlow 调用 Triton Add | 入门 Add（可选） | [`tensorflow_triton_add`](./frontend_integration/tensorflow_triton_add/README.md)：通过 TensorFlow 注册与适配入图，由 GE 加载 npubin 并下发 Triton kernel，无需运行原生样例。 |

## 通用开发流程

### 1. 编写自定义算子交付件

自定义算子交付件通常是一个可被 GE / 框架插件加载的 `.so`，核心是实现 `inc/graph_metadef/external/graph/custom_op.h` 中的能力接口，并通过 `REG_AUTO_MAPPING_OP` 注册。GE 原生构图场景还需要提供 `REG_OP` proto 头文件，描述算子的输入、输出和属性，供构图侧创建 op type 时使用。

当前提供接口功能用途：

| 接口 / 宏                 | 用途                                                           |
|------------------------|--------------------------------------------------------------|
| `class BaseCustomOp`   | 自定义算子能力接口的公共基类，用户实现类按需组合继承其他能力接口。                            |
| `class EagerExecuteOp` | 运行时执行能力，可获取输入 Tensor、申请输出 Tensor、申请 workspace 并发起 kernel 调用。 |
| `class HostCpuExecuteOp` | Host 侧执行能力，可获取输入 Tensor、申请输出 Tensor，并在常量折叠或 Host CPU 运行时完成计算。 |
| `class ArgsUpdater`    | 回调式地址刷新能力，I/O 地址变化时由 GE 回调 `UpdateHostArgs` 更新已有 args buffer。       |
| `class AnnotatedArgsOp` | 声明式地址刷新能力，编译期通过 `DeclareLaunchArgs` 标注输入、输出和 workspace 地址槽位，由 GE 生成任务并完成地址刷新。 |
| `class ShapeInferOp`   | Shape / DataType 推导能力，用于在编译或构图阶段设置输出描述。                      |
| `class CompilableOp`   | 在线编译能力，适合在 GE/ATC 编译过程中读取输入元信息、编译 kernel 或准备编译产物。            |
| `class PortableOp`     | 序列化 / 反序列化能力，用于在 OM 保存和加载阶段序列化 / 反序列化自定义算子kernel bin。        |
| `REG_OP`               | 定义 GE 原生构图可见的算子 proto，通常随交付件复制到 `op_graph/include/`。         |
| `REG_AUTO_MAPPING_OP`  | 静态注册自定义算子类型和创建宏，GE 按算子类型创建对应实现类。                             |

接口组合按场景选择：

| 场景                     | 推荐实现                                                                  |
|------------------------|-----------------------------------------------------------------------|
| HostCpu 常量折叠             | `HostCpuExecuteOp` + `ShapeInferOp(可选)`                                |
| 动态图在线执行                | `EagerExecuteOp` + `ShapeInferOp(可选)`                                 |
| 动态图在线执行 + 算子在线编译       | `EagerExecuteOp` + `CompilableOp` + `ShapeInferOp(可选)`                |
| 离线 OM 执行，由算子自行序列化编译产物 | `EagerExecuteOp` + `CompilableOp` + `ShapeInferOp(可选)` + `PortableOp` |
| 回调式地址刷新 + 在线执行          | `EagerExecuteOp` + `ArgsUpdater` + `ShapeInferOp(可选)`                  |
| 声明式地址刷新 + 在线执行 + 算子在线编译 | `CompilableOp` + `AnnotatedArgsOp` + `ShapeInferOp(可选)`                |
| 声明式地址刷新 + 离线 OM + 算子在线编译 | `CompilableOp` + `AnnotatedArgsOp` + `ShapeInferOp(可选)` |

交付件命名可以按样例自行选择，但需要保证算子类型、注册类名和构图侧使用的 op type 对齐。源码文件名不带语言前缀（语言由 `cpp/`、`python/` 目录表达）；同一算子存在 C++ 与 Python 两套实现时，用 op type 前缀区分，例如 C++ `GettingStartedAddCustom` 对应 Python `PythonGettingStartedAdd`。

### 2. 配置交付件路径

自定义算子交付件需要通过 `ASCEND_CUSTOM_OPP_PATH` 暴露给 GE / ATC / 框架插件。推荐按 OPP 包根目录组织：

```text
<custom_opp_root>/
├── op_graph
│   ├── include
│   │   └── xxx_custom.h
│   └── lib
│       └── <os>
│           └── <arch>
│               └── libxxx_custom_op.so
└── framework
    └── tensorflow
        └── npu_supported_ops.json  // TensorFlow 入图时需要
```
GE构图配置方式：

```bash
export ASCEND_CUSTOM_OPP_PATH="<custom_opp_root>:$ASCEND_CUSTOM_OPP_PATH"
```

`<os>/<arch>` 按运行环境选择，例如 `linux/x86_64`、`linux/aarch64`。离线保存 OM 时，如果模型需要携带自定义算子 so，GE 会基于运行环境读取 `<custom_opp_root>/op_graph/lib/<os>/<arch>/` 下的 `.so` 交付件。

样例的 OPP 交付件统一放在各入口目录下的 `output/`。`compilable_portable_add` 的 Python 入口分别将在线和离线 OPP 包放在 `output/online/` 和 `output/offline/`，避免同名库相互覆盖。手动配置 `ASCEND_CUSTOM_OPP_PATH` 时，请指向对应的 OPP 根目录；Python 样例还需按各自 README 配置插件目录。

### 3. 构图和前端接入

GE 原生构图时，构图侧需要能看到 `REG_OP` proto 头文件，并在图中创建与 `REG_AUTO_MAPPING_OP` 注册名一致的 op type。参考 `compilable_portable_add` 和 `data_dependent_shape_where_like`。

PyTorch / TorchAir 入图时，除了 GE 侧自定义算子 `.so`，还需要 Python / PyTorch 侧的注册和转换逻辑：

| 前端 | 额外交付件 / 配置 |
| --- | --- |
| PyTorch + TorchAir | 需要 `TORCH_LIBRARY` / `TORCH_LIBRARY_IMPL` 注册 Python 可见算子，并通过 TorchAir converter 将 PyTorch 节点映射到 GE 自定义算子。 |
| TensorFlow | 需要 TensorFlow 侧自定义算子 `.so`，并提供框架插件可识别的 `npu_supported_ops.json`；TensorFlow Adapter 处理构图后会带入 GE 侧 `REG_OP` 信息。 |

不同前端的“入图”职责不同，但最终都需要让 GE 图里的 op type 能映射到自定义算子实现类。

### 4. 编译和运行

常见运行方式：

| 方式 | 说明                              | 接口要求 |
| --- |---------------------------------| --- |
| 在线 / 直接执行 | 进程内构图后直接执行，或框架图模式运行时执行。         | 通常需要 `EagerExecuteOp`，并按需实现 `ShapeInferOp`。 |
| 离线 OM | 构图后经 ATC 生成离线 OM 模型，再由 ACL 加载执行。 | 根据执行路径选择自定义数据和 kernel 下发数据的保存方式。 |

离线交付包含三个部分：

- **算子实现库**可以由 GE 随 OM 打包。
- **算子管理的数据**可以通过 `PortableOp` 自行序列化和恢复，例如编译后的 kernel 二进制。
- **声明式 kernel 下发数据**由 `AnnotatedArgsOp` 通过 `DeclareLaunchArgs` 提交给 GE。GE 可以把这些数据保存到 OM 并在运行时下发任务。

声明式路径可以在不实现 `PortableOp` 的情况下生成 OM。如果运行所需的数据未通过以上两种机制保存，算子需要另行提供这些数据。

### 5. 开发检查项

- 算子类型名、注册类名、构图侧 op type 保持一致。
- kernel bin、源码来源明确，路径不要依赖临时工作目录。
- `ASCEND_CUSTOM_OPP_PATH` 指向 OPP 包根目录，而不是随意指向某个 `.so` 所在目录，除非对应 sample 明确采用简化目录。
- TensorFlow / PyTorch 入图场景同时检查框架侧交付件和 GE 侧交付件是否都已加载。
