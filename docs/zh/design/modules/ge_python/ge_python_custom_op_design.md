# GE Python 自定义算子设计文档

## 1. 简介

### 1.1 目的

本文描述 GE Python 自定义算子的需求、设计边界、运行时接入方式和对外 Python API。读者包括 GE Python API 开发者、自定义算子样例维护者，以及需要使用 Python 编写自定义算子原型和能力实现的业务开发者。

### 1.2 范围

Python 自定义算子的完整定位是支持用户用 Python 描述自定义算子原型，并实现自定义算子的各类能力。V1 已完成执行和静态模型地址刷新闭环，并作为 V2 继续演进的基线，覆盖以下能力：

- Python 用户通过 `ge.custom_op` 编写 `execute` 执行逻辑，用户类无需继承能力基类。
- Python 用户可通过 `@register_kernel(backend=OpBackend.DEVICE|OpBackend.HOST)` 为同一实现类声明
  device、host 或双 backend `execute`；单个未装饰 `execute` 继续默认对应 device。
- `execute` 统一按 canonical IR 组装输入和属性；执行上下文通过 `get_execute_ctx()` 在回调内访问。
- Python 插件通过 `ASCEND_CUSTOM_OPP_PATH` 发现和导入。
- GE 初始化、在线编译和执行前幂等加载 Python custom op。
- C++ runtime 通过 `PythonCustomOpAdapter` 接入现有 `CustomOpFactory` / `CustomOpRegistry`。
- Python native module `_ge_custom_op_native` 提供 `EagerOpExecutionContext` 和 `HostCpuOpExecutionContext` borrowed view；`RuntimeAttrs` 为桥接层内部视图，不对外导出。
- Python 用户通过 `declare_launch_args` 实现 `AnnotatedArgsOp` 编译期回调，使用 `AnnotatedArgsContext`、`AnnotatedKernelArgs` 和 `AnnotatedKernelLaunchInfo` 声明 kernel 启动参数。
- Python 用户通过 schema-bound `compile` 实现图编译期回调，并通过 `get_compile_ctx()` 和 `get_compile_platform_info()` 查询编译上下文及平台信息。
- `ge.runtime` 提供 context 返回或入参所需的 `Tensor`、`StorageShape`、`StorageFormat`、`Shape`、`TensorPlacement` 等运行时数据结构。

V2 在 V1 执行能力的基础上扩展 Python 原型和 Meta 推导能力。当前阶段已经实现 Python 原型 creator、Adapter 注册事务和所有权管理，并打通编译期与 RT2 动态 Shape 的 Python `infer_meta` 调用链。

V2 中，被 `register_op` 装饰的 Python 函数负责 Meta 推导，本文统一称为 `infer_meta`，但不要求函数名必须是 `infer_meta`。该函数按照算子原型接收输入 `TensorDesc`（包括可选输入和动态输入）及属性值，返回一个或多个描述输出 shape 和 data type 的 `TensorDesc`；它不读取输入 Tensor 数据，也不执行算子 kernel。

V2 具体覆盖以下内容：

- 提供 `ge.runtime.TensorDesc`，并通过 `ge.custom_op.register_op` 从 Python 函数签名声明、校验和收集自定义算子原型。
- 将 Python 原型深拷贝到 C++ 并注册到 `OperatorFactory`，支持幂等注册、冲突检测、所有权管理、卸载和失败回滚。
- 解耦原型与实现的注册顺序，以及 Adapter descriptor、回调和 holder 生命周期，支持只有 Python 原型和 Meta 推导、没有 Python `execute` 实现的 infer-only 算子。
- 打通 `infer_meta` 执行链路，包括按 canonical IR 构造输入和属性、调用 Python 函数、校验全部返回结果并统一提交。
- 编译期一次调用 `infer_meta` 得到全部输出 shape 和 dtype，并原子回写 shape、dtype 和 origin dtype；RT2 动态 shape 场景复用同一回调，但运行期只更新 shape。
- 补齐公开 API、类型声明、样例、中英文资料和 NPU 端到端验证，并保证已有 schema-bound `execute` 和 C++ 原型配合 Python 实现不回归。

V2 完成后仍不覆盖以下内容：

- 不向 Python 直接暴露 `ShapeInferOp`、`CompilableOp`、`ArgsUpdater` 等 C++ `BaseCustomOp` 能力接口；V2 的 Meta 推导通过 `infer_meta` 回调提供。
- 读取输入 Tensor 数据的 data-dependent infer。
- InferShapeRange、format、符号化推导和 shape rule 生成。
- ES API 自动生成。
- device/host 之外的其它 Python execute backend。
- Python 侧 `KernelArgs` / `MallocReadOnlyDevArgs` 对外封装。
- Bridge、native 和 Adapter 的独立升级兼容；V2 仍按同批构建、整体替换和重启生效管理。

## 2. 总体概述

### 2.1 软件概述

GE 支持通过自定义算子扩展算子原型、编译期能力和运行期执行能力。传统 C++ 自定义算子通过定义算子原型、实现 `BaseCustomOp` 及其能力接口，并注册 creator 到 `CustomOpFactory`，在编译和执行阶段被 GE 创建并调用。

Python 自定义算子目标是让自定义算子的原型和各类能力逐步具备 Python 实现形态。当前版本开放执行和静态模型地址刷新能力：用户仍按现有 OPP / op proto 机制提供算子定义和 kernel。device 路径把运行时 `EagerOpExecutionContext` 包装成 Python borrowed view；host 路径使用独立的 `HostCpuOpExecutionContext` borrowed view。两条路径按 backend 回调用户类中对应的 `execute`。AnnotatedArgs 路径在编译期把 `AnnotatedArgsContext` 包装成 Python borrowed view，回调 `declare_launch_args` 生成 `args_format`，供静态模型加载时刷新地址。

执行入口统一为 schema-bound `execute`，由 bridge 根据 canonical IR 和运行时 context 组装输入、属性实参；方法需要上下文能力时通过 `get_execute_ctx()` 获取 borrowed view。该形式共用 adapter、holder 和 borrowed view 生命周期。

### 2.2 产品环境介绍

Python custom op 是 GE Python 体系的一部分，与 Python pass 共享以下设计思想：

- Python 代码位于 `ge_py` 包内。
- 版本敏感的 native 能力由 Python minor version 对应的 artifact 承载。
- C++ 主体不直接暴露 Python 对象生命周期，Python 相关逻辑收敛在 bridge/native 组件中。

实际模块边界如下：

| 模块 | 位置 | 职责 |
|------|------|------|
| Python API | `api/python/ge/ge/custom_op/` | 实现方法反射、注册实现、插件发现、bridge helper |
| Runtime types | `api/python/ge/ge/runtime/` | `Tensor`、`StorageShape`、`StorageFormat` 等运行时数据结构 |
| Native context | `api/python/ge/ge/custom_op/native_bindings/` | `_ge_custom_op_native`，绑定 Eager、Host CPU、Compile、AnnotatedArgs、InferShape context、参数 builder 及 `RuntimeAttrs` |
| Runtime loader | `runtime/custom_op/custom_op_loader.cc` | 统一加载 C++ custom op 和 Python custom op |
| Bridge loader | `runtime/custom_op/python_custom_op_bridge_loader.cc` | 选择 artifact、加载 `libge_python_custom_op_bridge.so`、注册 creator |
| Pybind bridge | `runtime/custom_op/python_custom_op_pybind_bridge.cc` | 导入 Python bridge 模块、创建 holder、按 device/host 回调 `execute`，并回调 `compile` / `declare_launch_args` |
| Proto runtime | `runtime/custom_op/python_custom_op_proto.*` | 深拷贝 C POD 原型并注册 `OperatorFactory` creator |
| Adapter | `runtime/custom_op/python_custom_op_adapter.*` | 作为 C++ `BaseCustomOp` 实例接入现有运行时 |
| Capability helper | `inc/graph_metadef/graph/custom_op/` | `CustomOpCapability` 和 `CustomOpCast<T>` |

### 2.3 软件功能

V1 功能包括：

- `@register_op_impl(op_type=...)` 注册 Python 自定义算子实现。
- `@register_kernel(backend=...)` 在一个实现类中按 backend 收集同名 `execute`；支持 device-only、
  host-only 和 device+host。
- `@register_op(op_type=..., mutates_args=..., output_names=None)` 根据 Python 函数签名收集自定义算子原型。
- bridge 将 Python 原型同步注册为 `OperatorFactory` creator，并从生效 creator 收集 canonical IR；编译期和 RT2 通过统一 callback 调用 `infer_meta`。
- `output_names` 可按返回注解的输出槽位顺序指定全部名称；不传时保留自动命名。名称须为非空、不含空字符且互不重复的字符串，动态输出占一个槽位。输出与输入同名时表示引用该输入，无需另传 `mutates_args`。非空 `mutates_args` 与非 `None` 的 `output_names` 互斥，同时传入即抛出 `ValueError`，不定义覆盖优先级；空元组或空列表不触发互斥限制。输出声明的容器类型、参数互斥及显式输出名称校验集中在 `_validate_output_args`，校验通过后构造输出；仅未指定 `output_names` 时解析引用关系。实现注册前必须存在可查询的 canonical IR。
- `register_op_impl` 反射实现类上的可调用 `execute`、`compile`、`declare_launch_args` 方法并声明对应能力，不要求继承任何能力基类。
- `execute` 接收按 canonical IR 组装的输入和属性；上下文通过 `get_execute_ctx()` 获取。
- `EagerOpExecutionContext` 支持输入输出 tensor 查询、动态输入实例数、运行时属性读取、输出/工作区分配和 stream 获取。
- `HostCpuOpExecutionContext` 支持 Host 输出查询、Host 输出分配和 Ref 输出。
- `declare_launch_args` 支持按 canonical IR 将输入和输出组装为位置参数，并将属性组装为 keyword-only 参数；回调通过 `get_declare_launch_args_ctx()` 创建参数 builder、申请 workspace、添加 kernel launch。`append_input` / `append_output` 的 index 使用计算节点输入输出的实例平铺 index。
- `compile` 按 canonical IR 组装输入、输出和属性，通过 `get_compile_ctx()` 查询编译option，通过 `get_compile_platform_info()` 查询平台资源、核数和SoC信息；该回调只用于图编译，模型加载和执行阶段不调用。
- `declare_launch_args` 可通过 `AnnotatedArgsContext.request_attached_stream(key)` 申请**逻辑辅流 ID**，并用 `add_launch(info, args, predecessors)` 的可选 `predecessors` 声明前驱依赖。该方法**恒返回有效 token**：省略 / `None` / `[]` 三者等价，native 绑定一律调 C++ 三参重载，故每个 launch 都可被后续 launch 依赖——`predecessors` 只表达输入语义「我的前驱是谁」，不兼带决定输出语义「我能否被依赖」。`stream_id` 校验由"必须等于主流 ID"放宽为"主流 ID 或本 context 申请到的辅流 ID"，且校验仍在消费 `args` 之前。
- `execute` 可通过 `EagerOpExecutionContext.request_attached_stream(key, flags=0)` 按 key 申请框架托管的**物理辅流**（返回 `Optional[int]` 裸句柄，`None` 为可降级分支），主辅流同步由算子用 `acl.rt` event 完成；V1 与 RT2 共用同一 C++ 通路，Python 绑定零分支。
- `declare_resource_usage` 按 canonical IR 组装输入、输出和属性，通过 `get_resource_usage_ctx().report_attached_stream(keys)` 在**编译期**申报运行期将请求的辅流 key，框架按模型求并集去重后写入 `eager_custom_op_stream_num`。该回调采用与 `compile` 相同的**严格发现**语义；且必须与 device `execute` 共存——由 `registry._get_interfaces` 在**注册前**校验，缺失时抛 `TypeError` 并指明类名。这么早校验是因为 C++ 侧 `PythonCustomOpAdapterCallbacks::IsValid` 对同一组合也判非法，但它处于逐算子注册循环中、首个失败即整批中止，会让**一个**算子的手误拖垮该 bridge 内全部 Python 算子注册；前移到 Python 侧可把影响面限制在写错的那个类。（C++ `model_builder.cc` 的 `GetResourceUsageReporter` 对声明式算子是静默跳过以防双计，Python 侧选择提前报错而非静默忽略，避免「申报值永不兑现」的虚计。）
- `ASCEND_CUSTOM_OPP_PATH` 同时承载现有 C++ custom op OPP 路径和 Python custom op 文件/包路径。
- GE 初始化和 `GraphManager::PreRun()` 会在需要时幂等加载 Python custom op，使 `OpsKernelInfo` 刷新前能看到对应 op type。

### 2.4 设计约束

- 不改变 AscendIR 图结构、op proto 格式和 OM 文件格式。
- 不在 `graph_metadef/register` 中直接引入 Python runtime 或 pybind 依赖。
- Python 入口失败只在实际存在 Python custom op 入口时影响加载；没有 Python 文件/包时直接跳过。
- `EagerOpExecutionContext`、`AnnotatedArgsContext` 以及由它们返回的 `Tensor` 等 borrowed view 只能在当前回调内使用；`AnnotatedKernelArgs` 被 `add_launch` 消费后不可复用。
- Python `execute` 的返回值当前不作为状态码使用；正常返回表示成功，抛出异常表示失败。
- Python custom op 由 C++ adapter 声明 `EagerExecuteOp`、`HostCpuExecuteOp`、`CompilableOp`、
  `AnnotatedArgsOp` 和 `PortableOp` capability；实际可见接口由 descriptor capability bitmask 过滤。
- schema-bound 形式依赖已有算子原型的 canonical IR。bridge 加载 descriptor 时收集 canonical IR，并在创建 holder 和调用业务 callback 之前调用 `validate_op_impl_descriptor`，一次性校验 schema-bound 签名：`execute` 校验 IR 输入和属性，不把输出参数纳入签名；`compile` 和 `declare_launch_args` 校验输入、输出、属性并要求显式声明 `-> None`；三个 callback 的实际返回值也必须为`None`。runtime callback 只组装实参并调用业务方法，不再校验签名；校验结果属于 descriptor 加载阶段，不进入 holder 生命周期。
- 跨 SO 的 proto/Adapter descriptor 是同步借用的 C POD view，runtime callback 返回前必须完成校验和深拷贝。
- Python 原型允许覆盖内置原型；若 `CustomOpFactory` 已存在同名 C++ 或 Python 自定义算子，则视为自定义算子冲突。
- 实例缓存与公共能力查询以 priority 为收敛域：同 `op_type` 同 priority 下，动态类型相同的实现跨 engine/backend 共享同一实例；`GetCustomOpCommonCapability` 在 priority 子树内做唯一 provider 检查，engine 维度不参与筛选——不同实现类在同一 priority 下同时提供同一公共能力时查询失败并报错。
- schema-bound 回调分别通过 `get_execute_ctx()`、`get_compile_ctx()` 或 `get_declare_launch_args_ctx()` 获取当前 context；该绑定只在当前回调动态作用域内有效。
- Python custom op native/bridge 与构建时 Python ABI 相关，不提供跨 Python minor version 兼容承诺。
- bridge C ABI 升级为 v2。新增 `serialize`/`deserialize` callback、device/host `execute` 的差异化 context callback，并在函数表末尾追加四个模型级 scope 恢复指针——`collect_deployment_artifacts`/`restore_model_scope`/`collect_model_scope_proto_op_types`/`close_model_scope`，服务 Python 源码打包进 OM 的加载侧恢复，见 `docs/zh/design/features/so_in_om.md`。声明 `kPortable` 时要求 `PythonCustomOpAdapterCallbacks` 的两个 callback 均非空。 `serialize`/`deserialize` 回调只传 holder 与 `bytes` buffer，不传递 context。canonical IR 由bridge 通过 run 包公共接口查询，不通过私有 ABI 投影传递。
- 辅流句柄**不得跨回调缓存**：`CustomOpFactory::CreateOrGetCustomOp` 按 `(op_type, backend, priority, engine)` 缓存算子实例，同一 Python 实现类实例服务全部同类型节点、全部模型与执行器；而辅流容器是 per-`DavinciModel`（V1）/ per-`ModelV2Executor`（RT2）的，缓存会拿到别的执行实例的物理流甚至悬垂句柄。
- pyACL Event 由算子管理。模型重放时，录制的任务仍会引用 Event。只有在引用 Event 的任务全部完成且模型无需再重放时，才能销毁 Event。同一算子实现服务多个模型执行实例时，应为各执行实例分别管理 Event。宿主侧回调串行执行无法保证设备任务互不重叠。
- 新增绑定**不释放 GIL**：与 `api/python/ge/` 既有绑定一致（该目录全量 grep `gil_scoped_release|call_guard` 零命中，P-5）。C++ 侧辅流容器无锁，其安全性依赖 V1 下沉期串行与 RT2 唯一 memory worker 串行；释放 GIL 会允许用户在 `execute` 内起 Python 线程并发申请，破坏该前提。声明式侧的 `declare_launch_args` 在编译期逐节点串行调用，同样不引入新的并发前提。
- bridge C ABI **仍为 v2**（版本号是商发版本之间的兼容标志，v2 尚未商发，故同一未商发世代内的 callbacks 字段演进不递增计数）：`PythonCustomOpAdapterCallbacks` **末尾**追加 `declare_resource_usage` 函数指针（禁止插入/重排）。bridge / native / adapter 按同批构建、整体替换、重启生效管理；跨商发版本变更字段布局时，`kPythonCustomOpBridgeAbiVersion`、`_artifact_utils.BRIDGE_ABI_VERSION`、`api/python/ge/CMakeLists.txt` 的 `GE_PYTHON_CUSTOM_OP_BRIDGE_ABI_VERSION` 三处必须同步。


### 2.5 假设和依赖关系

- GE / ATC / Executor 入口在 `LoadCustomOps()` 前调用 `GePythonRuntimeManager::EnsureReady()`，解释器初始化失败按现有入口策略告警继续。`EnsureReady()` 无论附着宿主已初始化的解释器还是自行 `Py_Initialize`，都会用该解释器自身的 `sysconfig` 把 `DESTSHARED`（lib-dynload）、`platstdlib/lib-dynload` 和 purelib/platlib 补进 `sys.path`（只追加不插入，已存在则跳过；脚本失败只告警），避免宿主裁剪过的搜索路径使标准库 C 扩展在 bridge 导入期 `ModuleNotFoundError`。
- `ASCEND_CUSTOM_OPP_PATH` 中的 Python 入口是 `.py` 文件，或目录下一层非 `_` 开头 `.py` 文件，或带 `__init__.py` 的包目录。
- 对未使用 Python `register_op` 的算子，V1 兼容路径中的算子原型和 shape/dtype 推导仍由用户按现有 C++ / OPP 方式提供；Python `register_op` 算子使用本 V2 的 `infer_meta` 路径。
- Python custom op 样例依赖 ACL Python runtime 和与 run 包匹配的 Python 环境。
- `declare_launch_args` 仅在编译期依赖 Python 注册环境。新 OM 通过 `_custom_task_args_mode` 保存最终选择的刷新方式，并通过 `args_format` 保存 launch 布局；静态模型加载时以显式模式为准，运行期不再回调 `declare_launch_args`。但加载期仍会执行 `PYTHON_CUSTOM_OPS` 分区中的内嵌源码以恢复算子 creator，故加载进程需具备 Python 运行时（缺失时 `LoadCustomOpRegistry` 点名失败）。没有该属性的旧 OM 保留 registry 查询和 `args_format` 兼容兜底。
- `compile` 在图编译阶段执行，编译上下文和平台信息只在当前回调内有效，回调自身的上下文对象不写入 OM。OM 承载三类产物：Python 实现以源码快照写入 `PYTHON_CUSTOM_OPS` 分区（加载期执行以恢复 creator）；声明 `portable` 的算子其实例状态写入 `CUSTOM_OPS` 分区；AnnotatedArgs 的 kernel binary 经 `AnnotatedKernelLaunchInfo` 写入 TaskDef。

## 3. 特性需求分析与设计

### 3.1 整体介绍

Python custom op 在已有 custom op 框架上增加一层 Python 执行实现：

```text
用户 Python 模块
  -> @register_op_impl(op_type="AddPythonCustomOp")
  -> ge.custom_op registry 保存 descriptor

GE 初始化 / PreRun
  -> LoadCustomOps()
  -> PreProcessForCustomOp() 加载 C++ custom op
  -> NeedLoadPythonCustomOps() 判断 ASCEND_CUSTOM_OPP_PATH 是否存在 Python 入口
  -> LoadPythonCustomOps()
  -> 加载 libge_python_custom_op_bridge.so 和 _ge_custom_op_native.so
  -> ge.custom_op._bridge.load_and_get_op_impl_descriptors()
  -> bridge 收集 canonical IR，并调用 validate_op_impl_descriptor 一次性校验 descriptor
  -> CustomOpFactory::RegisterCustomOpCreator()

运行时执行
  -> CustomOpRegistry 创建 PythonCustomOpAdapter
  -> bridge holder 收集并持有 canonical IR 快照；签名已在 descriptor 加载阶段校验
  -> CustomOpCast<EagerExecuteOp>()
  -> PythonCustomOpAdapter::Execute(ctx)
  -> ge.custom_op._bridge.call_execute(instance_id, "device", ir_meta, python_ctx)
  -> schema-bound execute(*inputs, **attrs)

离线编译地址声明
  -> CustomOpCast<AnnotatedArgsOp>()
  -> PythonCustomOpAdapter::DeclareLaunchArgs(ctx)
  -> bridge holder 使用其 canonical IR 快照包装 AnnotatedArgsContext；runtime 不再校验签名
  -> schema-bound declare_launch_args(*inputs, *outputs, **attrs)
  -> append_input/append_output 使用实例平铺 index，add_launch 生成 args_format

静态模型加载
  -> 读取 _custom_task_args_mode，得到编译期最终选择的刷新方式
  -> 旧 OM 没有该属性时，先查询 registry，再使用 args_format 兼容兜底
  -> 按 OM 中 args_format 刷新输入、输出、workspace 和 scalar 地址
  -> 执行 PYTHON_CUSTOM_OPS 内嵌源码恢复 creator（不回调 compile/declare_launch_args）
```

### 3.2 功能需求

#### 3.2.1 Python Eager 执行接口

**介绍**

用户在普通 Python 类中实现可调用的 schema-bound `execute` 方法。bridge 根据 canonical IR 绑定输入和属性。
单个未使用 `register_kernel` 的 `execute` 默认是 device；多个 backend 必须为每一个同名 `execute` 使用
`@register_kernel`。被装饰的 `execute` 支持普通实例方法、`staticmethod` 和 `classmethod`，组合时
`register_kernel` 必须位于最外层。

继承 kernel 时沿 Python 方法解析顺序（MRO）查找可见的 `execute`。已注册但没有 kernel 且未声明
`execute` 的基类不阻断后续查找；显式声明不可调用的 `execute`（如 `None`）会遮蔽更远基类的
实现并停止继承。继承已注册 kernel 时保留其 backend，未装饰的普通 `execute` 默认使用 device；
本类的 backend 声明优先。

```python
# schema-bound 形式，参数顺序与 canonical IR 一致
def execute(self, x, optional_y, dynamic_z, *, alpha, axes) -> None:
    ...
```

```python
@register_op_impl(op_type="MyCustomOp")
class MyCustomOpImpl:
    @register_kernel(backend=OpBackend.DEVICE)
    def execute(self, x, *, alpha) -> None:
        ...

    @register_kernel(backend=OpBackend.HOST)
    def execute(self, x, *, alpha) -> None:
        ...
```

**输入**

- schema-bound 输入：`REQUIRED_INPUT` 传单个 `Tensor`，`OPTIONAL_INPUT` 传 `Tensor` 或 `None`，`DYNAMIC_INPUT` 传按实例顺序排列的 `Tensor` 列表。
- schema-bound 属性：bridge 按 canonical IR 属性顺序读取运行时属性，再以 IR 属性名作为 keyword argument。

**处理**

- bridge 加载 descriptor 时通过 run 包正式公共接口 `GetRegisteredIrDef(op_type)` 收集 canonical IR，并在创建 holder 和业务 callback 之前调用 `validate_op_impl_descriptor` 校验 Python `execute` 的输入和属性签名。IR 输出不纳入 `execute` 签名，返回注解必须为 `None`，实际返回值也必须为 `None`。
- holder 创建时再次收集并持有运行期所需的 canonical IR 快照；runtime schema-bound 调用只按该快照的 IR 顺序从 Eager 或 Host CPU context 读取输入和属性，并按 backend 调用已保存的函数对象，不再校验签名。
- schema-bound 回调期间，`get_execute_ctx()` 返回当前 context；嵌套调用结束后恢复外层绑定。
- Python bridge 在 `finally` 中调用 `ctx._invalidate()`，使 context 及其派生 borrowed view 失效。

**输出**

- 正常返回表示执行成功。
- 用户应通过抛出异常表达失败。
- schema-bound descriptor 缺少 canonical IR 时，主要在 descriptor 加载/注册阶段失败，此时尚未创建 holder 或 callback context。

#### 3.2.2 Python AnnotatedArgs 地址刷新接口

**介绍**

用户实现 `declare_launch_args` 方法，在 ATC/GE 编译阶段声明每个 kernel launch 的参数顺序。该方法只支持 schema-bound 形式：bridge 根据 canonical IR 依次组装输入、输出和属性，用户通过 `get_declare_launch_args_ctx()` 获取当前 `AnnotatedArgsContext`。

**输入**

- required/optional/dynamic 输入和输出按 canonical IR 展开为 Python 参数；dynamic 槽位传按实例顺序排列的 `Tensor` 列表。
- 属性以 IR 属性名作为 keyword argument。
- `append_input(instance_index, tensor)` 和 `append_output(instance_index, tensor)` 的 `instance_index` 是计算节点输入或输出的实例平铺 index，不是 IR 槽位 index。

**处理**

- 回调使用 `create_kernel_args()` 为一次 launch 创建有序参数 builder，可追加输入、输出、workspace 和 scalar。
- `malloc_workspace(size)` 每次返回带 workspace index 的地址对象；`append_workspace` 按该 index 记录刷新项。
- `add_launch(launch_info, args)` 消费参数 builder 并写入 AnnotatedArgs 描述；已消费 builder 不可复用。
- bridge 在 descriptor 加载阶段调用 `validate_op_impl_descriptor`，校验 Python 方法签名与 canonical IR 一致；runtime callback 不再校验签名，但会检查实际返回值必须为 `None`。每次回调结束后始终在 `finally` 中使 context 及派生 borrowed view 失效。

**输出**

- 编译结果将最终选择的刷新方式保存到 `_custom_task_args_mode`，并将 launch 参数格式保存到 `args_format`。
- 静态模型加载阶段根据显式模式选择刷新路径；AnnotatedArgs 路径消费 `args_format` 且不回调 Python。只有没有该属性的旧 OM 才查询 registry，并使用 `args_format` 兼容兜底。

#### 3.2.3 Python Compile 图编译接口

**介绍**

用户实现`compile`方法声明图编译能力。该方法只支持schema-bound形式，GE根据Ascend IR算子原型按顺序传入输入、输出和属性参数。

**输入**

- 输入和输出作为位置参数传入，required input/output使用`Tensor`，optional input使用`Optional[Tensor]`，dynamic input/output使用`List[Tensor]`。
- 属性作为keyword-only参数传入，名称、顺序和类型与Ascend IR算子原型一致。

**处理**

- bridge在descriptor加载阶段校验`compile`方法签名，并在回调中通过`get_compile_ctx()`提供编译option查询，通过`get_compile_platform_info()`提供平台资源、核数和SoC查询。
- 回调返回或抛出异常后，`OpCompileContext`、`CompilePlatformInfo`、输入输出`Tensor`和属性视图失效；返回值必须为`None`。

**输出**

- `compile`只在图编译阶段调用，不在模型加载和执行阶段调用。
- `compile`回调的上下文对象不写入OM。Python实现以源码快照写入`PYTHON_CUSTOM_OPS`分区，`portable`算子的实例状态写入`CUSTOM_OPS`分区，AnnotatedArgs的kernel binary经TaskDef写入OM。

#### 3.2.4 插件发现与注册

**介绍**

Python custom op 使用 `@register_op_impl(op_type=...)` 装饰器注册实现类。插件发现复用 `ASCEND_CUSTOM_OPP_PATH`，与现有 C++ OPP 路径保持同一配置入口。

**输入**

- `op_type`：非空字符串，与图中自定义算子的 op type 一致。
- 插件路径：`ASCEND_CUSTOM_OPP_PATH` 中的 `.py` 文件、普通目录或 Python package。

**处理**

- `register_op_impl` 装饰阶段只校验被装饰对象是具体（非抽象）class，并反射其能力。holder 创建时通过无参构造实例化该 class。
- registry 使用 class-local collector 在同名方法被覆盖前保存 `execute` 函数对象，并生成
  `backend -> KernelBinding`；legacy `execute` 映射为 device，`declare_launch_args` 映射为
  `annotated_args`，并生成 `descriptor_key = module_name:class_name:op_type`。
- 未实现任何受支持方法的 class 注册失败。装饰阶段不做 schema-bound 业务签名校验；随后 bridge 加载 descriptor、收集 canonical IR，并调用 `validate_op_impl_descriptor` 完成一次性签名校验，校验通过后才注册 C++ creator。
- `ge.custom_op.bootstrap.load_custom_op_plugins()` 通过 `ge._internal.plugin_loader` 导入环境变量路径下的 Python 插件。
- bridge 读取 `get_registered_op_impl_dicts()`，把 descriptor 转成 C++ 可消费的数据。

**输出**

每个 descriptor 至少包含：

| 字段 | 说明 |
|------|------|
| `descriptor_key` | Python 实现唯一键 |
| `op_type` | 自定义算子类型 |
| `module_name` | Python 模块名 |
| `class_name` | Python 类名 |
| `interfaces` | 能力列表，可包含 `"eager_execute"`、`"host_cpu_execute"`、`"compilable"`、`"annotated_args"`、`"portable"` 或其合法组合 |

其中，`interfaces` 是 C++ capability 的声明来源：device kernel 对应
`"eager_execute"`，host kernel 对应 `"host_cpu_execute"`。

#### 3.2.5 Native Context 接口

**介绍**

`_ge_custom_op_native` 绑定 `EagerOpExecutionContext`、`HostCpuOpExecutionContext`、
`AnnotatedArgsContext`、`InferShapeContext`、`AnnotatedKernelArgs`、`AnnotatedKernelLaunchInfo` 和
`RuntimeAttrs`。context 方法返回的 `Tensor`、`TensorDesc`、`StorageShape`、`StorageFormat` 等类型由
`ge.runtime` 提供。

**输入**

桥接层在执行入口注入 Python borrowed view。

**处理**

`EagerOpExecutionContext` 暴露以下公开方法：

| 方法 | 说明 |
|------|------|
| `malloc_output_tensor(index, shape, format, dtype)` | 为某个输出 tensor 申请 device 内存，并初始化输出 tensor 的基本信息 |
| `make_output_ref_input(output_index, input_index)` | 指定某输出的内存地址引用自某个输入 |
| `malloc_workspace(size)` | 分配 workspace 内存，placement 为 device，返回地址整数 |
| `get_output_tensor(index)` | 获取 index 指定的输出 `Tensor` |
| `get_stream()` | 获取所属执行流地址整数 |

`HostCpuOpExecutionContext` 公开 `get_output_tensor`、`malloc_output_tensor` 和
`make_output_ref_input`，输出分配在 Host；输入和属性由 bridge 按 canonical IR 组装为 `execute`
参数，输入/属性/输出查询接口与 Eager 一致绑定为内部 `_get_*` 接口，不进入公共 API 和类型桩；不提供
`get_stream` 和 `malloc_workspace`。

`AnnotatedArgsContext` 暴露 workspace 申请、stream id 查询、kernel 参数 builder 创建和 launch 添加能力；输入输出 tensor 与属性查询由内部 schema-bound 组装逻辑使用。`AnnotatedKernelArgs` 暴露 `append_input`、`append_output`、`append_workspace`、`append_scalar` 和 `append_custom_data_block`。

`AnnotatedKernelArgs.append_custom_data_block(data: bytes)`深拷贝非空字节串，通过C++ `CustomDataBlock`追加只读device数据块指针。绑定层用 `std::string` 按原始字节长度传递数据，保留其中的零字节。长度不会自动传给kernel；空数据抛出`ValueError`，非bytes抛出`TypeError`，失效或已消费对象抛出`RuntimeError`。沿用C++的数据大小限制及.omc、OM2不支持约束。

`RuntimeAttrs` 为桥接层内部的运行时属性 borrowed view，按属性 IR index 提供以下 typed reader，由桥接层根据 canonical IR 属性类型选择，不通过 `ge.custom_op` 对外导出：

| 属性类型 | 方法 |
|----------|------|
| 标量 | `get_int`、`get_float`、`get_bool`、`get_str`、`get_data_type`、`get_tensor` |
| 列表 | `get_list_int`、`get_list_float`、`get_list_bool`、`get_list_str`、`get_list_data_type`、`get_list_list_int` |
| 数量 | `get_attr_num()` |

**输出**

- tensor 相关方法返回 `ge.runtime.Tensor`。
- `infer_meta` 的输入和返回值使用 `ge.runtime.TensorDesc`；`TensorDesc.shape` 使用 `StorageShape`，`TensorDesc.data_type` 使用 `ge.graph.DataType`。
- shape/format 入参使用 `ge.runtime.StorageShape`、`ge.runtime.StorageFormat`。
- dtype 使用 `ge.graph.DataType`。
- stream、workspace 地址以 Python `int` 表示。
- 桥接层内部的 `RuntimeAttrs` 及其返回的 borrowed 对象随当前 context 一起失效。

#### 3.2.6 C++ Adapter 与能力检测

**介绍**

现有 C++ custom op 通过继承接口表达能力。Python custom op 使用单一 `PythonCustomOpAdapter`，因此需要 capability bitmask 保持能力检测语义。

**输入**

- Python descriptor 中的 `interfaces`。
- bridge 解析出的 `CustomOpCapabilityMask`。

**处理**

- `PythonCustomOpAdapter` 继承 `EagerExecuteOp`、`HostCpuExecuteOp`、`AnnotatedArgsOp`、
  `CompilableOp`、`ShapeInferOp`、`PortableOp`、`ArgsUpdater` 和 `CustomOpCapabilityProvider`。
- `PythonCustomOpAdapterCallbacks::IsValid()` 接受 `kEagerExecute`、`kHostCpuExecute`、`kCompilable`、
  `kAnnotatedArgs`、`kPortable` 及其合法组合，并校验能力对应的 callback 非空；声明 `kPortable` 时要求
  `serialize` 和 `deserialize` callback 同时非空。其它未声明能力对应的 callback 不参与校验。
- GE 内部能力检测使用 `CustomOpCast<T>()`。普通 C++ custom op 退化为 `dynamic_cast<T *>`，Python adapter 先检查 bitmask。

**输出**

- 支持 `kEagerExecute` 时，`Execute(ctx)` 转发到 Python。
- 支持 `kHostCpuExecute` 时，Host CPU `Execute(ctx)` 转发到 Python host kernel。
- 支持 `kCompilable` 时，`Compile(ctx)` 转发到 Python。
- 支持 `kAnnotatedArgs` 时，`DeclareLaunchArgs(ctx)` 转发到 Python。
- 支持 `kPortable` 时，`Serialize(vector)` 和 `Deserialize(vector)` 转发到 Python holder 的
  `serialize`/`deserialize` 实例方法；payload 按不透明 `bytes` 处理，每个方向各发生一次 Python/C++ `bytes`
  复制，不使用 borrowed buffer。
- 不支持的 `InferShape`、`InferDataType`、`UpdateHostArgs` 返回 `GRAPH_FAILED` 并记录日志。未声明
  `kPortable` 的 adapter 的 `Serialize`/`Deserialize` 同样返回 `GRAPH_FAILED`。

#### 3.2.7 加载、卸载与生命周期

**介绍**

Python custom op 加载由 `runtime/custom_op` 管理，避免 `graph_metadef/register` 直接依赖 Python runtime。

**处理**

- `custom_op::LoadCustomOps()` 先调用 `OpLibRegistry::PreProcessForCustomOp()` 加载 C++ custom op。
- `NeedLoadPythonCustomOps()` 仅在 `ASCEND_CUSTOM_OPP_PATH` 下发现 Python 文件或包时返回 true。
- `LoadPythonCustomOps()` 解析已加载 Python runtime key，选择 `custom_op/python_custom_op_artifacts/<python_tag>-<platform>` 下的 bridge/native artifact。
- `libge_python_custom_op_bridge.so` 通过 `GeGetPythonCustomOpBridgeApi()` 暴露 C ABI v2。
- bridge 导入 `_ge_custom_op_native` 和 `ge.custom_op._bridge`，一次获取 proto/impl snapshot；先注册全部 proto，再校验并注册 Adapter。
- `CustomOpLoader::LoadCustomOps()` 记录 Python custom op 是否已经加载，因此生命周期加载请求重复调用时会直接返回成功，不重复调用 bridge 注册入口。动态 `LoadPythonCustomOpsIfNeeded()` 路径不使用该状态，运行期间可以继续发现新增加的 Python custom op 路径。底层 `LoadPythonCustomOps()` 负责执行一次 bridge 注册尝试；注册失败后由调用方调用 `UnloadPythonCustomOps()` 清理本次产生的部分注册。
- `UnloadPythonCustomOps()` 先移除已注册的 Adapter creator，再一次性清理 Python 自定义算子 runtime registry，最后清理已注册的 proto creator。bridge loader 不再逐项注销 runtime entry，也不维护待清理状态。
- `UnloadCustomOps()` 采用 `active_users_` 引用计数管理生命周期：每次 `LoadCustomOps()` 使计数 +1，每次 `UnloadCustomOps()` 使计数 -1，仅当计数归零时才卸载 Python custom op、清理 Python holder/registry 并关闭 bridge。

**输出**

- Python proto 注册为 `OperatorFactory` creator；Python impl 根据 capability 注册 device、host 或两个
  `CustomOpFactory` creator。
- adapter 析构时销毁 Python holder，并 release runtime registry entry。
- 单项 runtime registry 注销仍受 active adapter 保护；进程卸载时先移除 Adapter creator，再批量清理 registry。

#### 3.2.8 Python Portable 状态接口

**介绍**

Portable 能力允许用户通过普通 Python 类上成对的 `serialize`/`deserialize` 实例方法声明算子状态快照能力。GE 不新增 Python `PortableOp` 基类、context、payload wrapper 或序列化工具，也不为 `register_op_impl` 新增声明参数。该接口在 Python holder、native bridge 和 C++ adapter 层面交付；源码快照与 Portable 状态打包进 OM 及加载期恢复见 `docs/zh/design/features/so_in_om.md`。

**输入**

- 实现类上成对存在的 `serialize` 和 `deserialize` 普通实例方法，签名固定为：

```python
def serialize(self) -> bytes: ...

def deserialize(self, data: bytes) -> None: ...
```

- `serialize` 返回非空 `bytes`，长度范围为 `1..UINT32_MAX`。
- `deserialize` 接收拥有自身存储的 Python `bytes`，返回 `None`。

**处理**

- `register_op_impl` 装饰阶段使用 `inspect.getattr_static` 静态解析 `serialize`/`deserialize` 属性，拒绝 `staticmethod`、`classmethod`、非可调用属性和单边存在。两个方法均不存在时不产生 `portable` capability，也不影响其他能力识别。
- 注册期严格校验签名：`self` 和 `data` 以外不允许额外参数；不允许默认值、keyword-only 参数、`*args` 或 `**kwargs`；参数和返回注解必须显式存在，字符串注解和 `from __future__ import annotations` 通过 `typing.get_type_hints` 解析。`serialize` 返回注解必须为 `bytes`，`deserialize` 数据参数注解必须为 `bytes`、返回注解必须为 `None`。`deserialize` 的数据参数名称不作要求。
- 注册期只校验 `cls()` 的调用签名可绑定空参数，不执行用户构造器；holder 创建期实际调用 `cls()`，构造异常按 holder 创建失败处理。待恢复 Portable 状态不能通过构造参数注入，只能由 `deserialize` 恢复。
- 校验通过后 descriptor 的 `interfaces` 增加唯一的 `portable` 条目，并映射为 `CustomOpCapability::kPortable`。
- `portable` 可与 `eager_execute`、`host_cpu_execute`、`compilable`、`annotated_args` 等 capability 独立组合，彼此不隐式包含。
- `PythonCustomOpAdapter::Serialize` 在调用前校验 capability、holder、callback 和输出 vector，清空输出后转发到 `callbacks.serialize`；`Deserialize` 在调用前校验 capability、holder、callback、data 和 size，拒绝空 vector，再转发到 `callbacks.deserialize`。
- bridge `call_serialize` 获取 GIL 后调用 holder 实例的 `serialize()`，校验返回值为非空 `bytes` 且长度不超过 `UINT32_MAX`，再复制到 C++ vector。bridge `call_deserialize` 获取 GIL 后将 C++ buffer 复制为拥有自身存储的 Python `bytes`，再调用 holder 实例的 `deserialize(data)`，校验返回值为 `None`。
- holder 生命周期：编译侧 `compile` 与后续 `serialize` 复用同一 holder；恢复侧创建新 holder，先通过 `cls()` 获得空实例，再调用一次 `deserialize()`，恢复后其他 capability 继续复用该实例。同一 adapter 的所有 capability 始终复用同一 holder。
- payload 对 GE 完全不透明：GE 不使用 pickle，不解析用户协议，不提供版本头、magic、checksum 或兼容性 fallback。用户代码通过普通 Python 编解码库自行实现 payload 协议。
- `serialize()` 不接收节点、模型或编译 context，可重复调用且必须返回当前状态的确定性快照，不得消费或清空实例状态。framework 不承诺每个实例或每个模型只调用一次。
- 不新增 per-holder 锁；纯 Python 状态受 GIL 保护，用户代码释放 GIL 后访问的 native 共享状态由用户自行同步。不创建新线程，不在模型执行热路径调用 `serialize` 或 `deserialize`。
- 日志只记录 descriptor/op 元数据、阶段、异常类型和长度，不得包含 payload 内容、脚本内容、kernel binary、Tensor 数据、设备地址或用户协议字段值。

**输出**

- 合法配对方法产生 `kPortable` capability，可独立存在或与 `kEagerExecute`、`kHostCpuExecute`、`kCompilable`、`kAnnotatedArgs` 组合。
- `serialize` 返回的 `bytes` 逐字节复制到 C++ vector；`deserialize` 接收的 `bytes` 拥有独立存储，Python 侧不持有 C++ 指针。
- Python 异常、非法返回值（非 `bytes`、空 `bytes`、超长、非 `None` 返回）和转换错误统一转换为 `GRAPH_FAILED`，不自动重试，不自动 fallback 到 compile，不保留半成功结果。

**显式排除**

- Portable 接口自身不新增 OM 分区、不改变模型缓存 key；源码快照与 Portable 状态分别复用 `PYTHON_CUSTOM_OPS`（分区类型 27）和既有 `CUSTOM_OPS` 分区随 OM 保存。
- Python 实现与模型级 registry 的加载期恢复由 `PYTHON_CUSTOM_OPS` 分区的恢复通路完成，见 `docs/zh/design/features/so_in_om.md`；Portable 接口只提供其中的状态序列化与反序列化回调。
- 不修改 `runtime/v1`、`runtime/v2`、AscendIR、图拆分、内存、流或 TaskDef 路径；模型加载链的改造位于 `base/common/helper` 与 `runtime/custom_op`。

### 3.3 非功能需求

#### 3.3.1 可维护性

- Python API、native context、bridge loader 和 adapter 分层清晰，避免 Python 逻辑散落到 graph 基础结构。
- Python pass 和 Python custom op 只复用内部 artifact/plugin loader 设计，不强行抽取未稳定公共接口。
- 对外 API 以 `ge.custom_op` 的 `__all__` 为边界，内部 `_bridge`、`_native` 和 `_artifact_utils` 不作为用户 API。

#### 3.3.2 可测试性

- Python UT 覆盖普通 class 注册、backend kernel 收集/冲突/分派、descriptor 加载阶段的 schema-bound
  签名校验、schema-bound 调用、Portable 配对方法与签名校验、`call_serialize`/`call_deserialize` 边界、
  context 作用域、holder 生命周期和环境变量插件加载。
- C++ UT 应覆盖 capability helper、canonical IR 查询、adapter 的 device/host execute 与 portable 转发、
  双 backend creator、loader 跳过/加载路径、bridge ABI 校验和 shutdown 顺序。
- 样例 `examples/custom_op/annotated_args_refresh_add_custom/{online,offline}/python` 分别验证公开 Python `register_op`/`infer_meta`/`register_op_impl` 与 Ascend C kernel 的在线、离线链路；两个在线算子均由 Python 实现，AnnotatedAddCustom 不再与 C++ creator 共存。

#### 3.3.3 可移植性

- native/bridge artifact 以 Python tag、platform tag 和 bridge ABI 选择。
- 当前不承诺跨 Python minor version 复用，要求构建和运行 Python 版本一致。

#### 3.3.4 可靠性

- 没有 Python custom op 入口时跳过加载，不影响既有 C++ custom op。
- 存在 Python custom op 入口但解释器未加载或未初始化时，loader 返回失败，避免在半初始化状态继续执行。
- `_scope` / `context` 的 `ContextVar` 统一经 `_context_var_compat` 获取：优先标准库 `contextvars`，`ImportError`（嵌入式解释器缺 `_contextvars` 扩展）时退化为 `threading.local`。GE 回调同步执行且加载期恢复由 C++ 侧 `offline_custom_op_registry_load_mutex` 串行化，两者语义等价；只提供 `get`/`set`/`reset`（token 语义），不提供 `copy_context`。
- bridge 导入期（任何 embedded source 执行之前）的 `ImportError` 单独识别为"嵌入式 Python 运行时环境不完整"，并在成功/失败日志中打印 `sys.executable`、`sys.prefix`、`DESTSHARED` 是否在 `sys.path` 及完整 `sys.path`，与算子源码执行失败区分开。
- borrowed view 统一在 `execute` 或 `declare_launch_args` 结束后失效，schema-bound context 绑定在正常返回和异常路径均被清理，减少跨回调悬挂引用风险。

#### 3.3.5 平台化要求

Python custom op 不区分芯片，不引入芯片分支。device/host kernel 能力由用户提供的 kernel 和 ACL/RT 接口决定。

#### 3.3.6 特性交叉分析

| 场景 | 适用性 | 分析说明 |
|------|--------|----------|
| 静态 Shape | 适用 | Eager 路径通过已有 `EagerExecuteOp` 调用点执行；AnnotatedArgs 路径在编译期记录刷新模式并生成 `args_format`，静态模型加载时据此刷新地址，不改变 DavinciModel 接口。 |
| 动态 Shape | 适用 | Eager/Host CPU context 提供动态输入实例数、tensor 查询和 runtime 元信息，bridge 在执行期组装 dynamic input 列表，不新增 RT2 lowering 数据。 |
| 动态 Shape 静态子图 | 适用 | 不新增 `DavinciModelCreate` / `DavinciModelCreateV2` 输入，不改变 v2 到 v1 边界数据。静态子图内如存在 custom op，仍通过已有 custom op registry 和 `EagerExecuteOp` 路径调用。 |
| 离线场景（atc 编译） | 适用 | atc 初始化并加载 Python custom op，执行 `declare_launch_args` 后把显式刷新模式和 `args_format` 保存到 OM。Python 实现的源码快照随 `PYTHON_CUSTOM_OPS` 分区打包进 OM，模型加载期执行内嵌源码恢复 creator；运行阶段使用序列化模式和布局，不执行 `compile`/`declare_launch_args` 等编译期回调，但加载进程需具备 Python 运行时（无 Python 时 `LoadCustomOpRegistry` 点名失败）。Eager `execute` 实现仍不能离线独立部署。 |
| 在线场景（框架适配） | 适用 | 在线初始化和 `GraphManager::PreRun()` 均可加载 Python custom op；前端仍需生成匹配的 op type、算子原型和必要 tensor 描述，schema-bound 调用复用该原型的 canonical IR。 |

## 4. 性能

### 4.1 模型编译时长

没有 Python custom op 入口时，`NeedLoadPythonCustomOps()` 只扫描 `ASCEND_CUSTOM_OPP_PATH` 下的一层 Python 文件/包，随后跳过 bridge 加载。存在 Python custom op 时，会增加 Python 插件 import、artifact 选择和 bridge 注册时间；这是使用该能力的固定初始化成本。

### 4.2 OM 大小和加载占用内存

Python 实现的源码快照写入新增的 `PYTHON_CUSTOM_OPS` 分区，OM 体积随被图使用的 Python 算子源码量增长；`portable` 算子的实例状态另写入 `CUSTOM_OPS` 分区。加载期进程内额外内存主要来自 Python 解释器、内嵌源码模块、bridge/native SO 和 Python holder。

### 4.3 执行性能

Python `execute` 路径会进入 Python GIL，并回调用户 Python 代码，性能不等同于 C++ custom op。schema-bound 形式还会按 IR 遍历输入和属性并创建 Python `list` / `dict` 实参，成本随原型参数数量线性增长。该接口主要用于开发便利性和 host 侧调度能力，不适合作为极致执行性能路径。执行热路径不额外打印高频日志；用户 Python 代码中的日志、动态分配、ACL 调用和 kernel args 管理由用户自行控制。

### 4.4 基准记录方法

在 NPU 构建环境分别记录单节点编译和 RT2 shape 推导的 median、p95，
并将其与 kernel 执行耗时分开。相同图分别使用空 infer-meta 回调和真实回调，
每种情况使用同一组 Python/runtime artifact 并在新进程中执行。回归值记录为
包含回调的耗时差；禁止混用不同 Python minor 版本或不同构建产物。

## 5. 接口设计

### 5.1 新增/修改接口描述

Python 对外 API 见 `docs/zh/api/graph_engine_api/python/ge/custom_op/`。当前公开接口如下：

| 接口 | 说明 |
|------|------|
| `execute` | 用户实现的 schema-bound 执行入口 |
| `serialize` | 用户实现的 Portable 状态快照方法，签名为 `serialize(self) -> bytes` |
| `deserialize` | 用户实现的 Portable 状态恢复方法，签名为 `deserialize(self, data: bytes) -> None` |
| `register_kernel` | 为同名 `execute` 显式声明 `device` 或 `host` backend |
| `OpBackend` | `register_kernel` 使用的 backend 枚举，成员为 `DEVICE`、`HOST` |
| `EagerOpExecutionContext` | 执行上下文 borrowed view；`request_attached_stream(key, flags=0)` 申请框架托管物理辅流 |
| `HostCpuOpExecutionContext` | Host CPU 执行上下文 borrowed view |
| `get_execute_ctx` | 获取当前 schema-bound 回调的执行上下文 |
| `declare_resource_usage` | 用户实现的 schema-bound 资源申报回调（编译期逐节点调用） |
| `get_resource_usage_ctx` | 获取当前 `declare_resource_usage` 回调的资源申报上下文 |
| `ResourceUsageContext` | 资源申报上下文 borrowed view；`report_attached_stream(keys)` 上报辅流 key 列表 |
| `register_op` | 声明并收集 Python 自定义算子原型 |
| `register_op_impl` | 注册实现类并反射其能力方法，包括 `execute`、`compile`、`declare_launch_args` 和成对的 `serialize`/`deserialize` |
| `get_registered_op_impls` | 获取 descriptor 对象列表 |
| `get_registered_op_impl_dicts` | 获取 bridge 字典列表 |
| `get_registered_op_impl_by_descriptor_key` | 按 descriptor key 查询 descriptor |
| `clear_registered_op_impls` | 清理 Python registry |

`ge.runtime` 公开提供 `TensorDesc`，作为 `register_op` infer-meta 函数的输入/输出类型。`ge.runtime` 中的 `Tensor`、`Shape`、`StorageShape`、`StorageFormat`、`TensorPlacement` 是 context 的入参/返回类型，不归入 `ge.custom_op` 的 `__all__`。Portable 的 `serialize`/`deserialize` 不引入新的公开类型；payload 直接使用 Python 内置 `bytes`。

### 5.2 接口检查项

| 检查项 | 子检查项 | 是否涉及 |
|--------|----------|----------|
| 接口说明 | 是否需要评审，评审需关注接口兼容和接口约束 | 涉及，新增 Python 对外 API |
| 接口说明 | 是否需要补充资料说明 | 涉及，已补 API 文档和样例 |
| 接口说明 | 是否明确接口原型、功能、返回值等说明 | 涉及，见 API 文档 |
| 接口兼容 | 修改前后行为是否发生变化 | 涉及；移除 Python 能力基类，统一为 schema-bound 调用形式 |
| 接口兼容 | 新接口在老版本上是否能正常工作 | 涉及，旧 run 包无对应 native/bridge 时不可用 |
| 接口约束 | 是否涉及使用场景、调用时序等约束 | 涉及，context/attrs 仅可在当前回调内使用，schema-bound 调用依赖 canonical IR |
| 接口约束 | 调用不满足约束时是否能清晰报错 | 涉及，Python 侧抛 `TypeError` / `ValueError` / `RuntimeError` |
| 接口约束 | 是否需要设计单独测试用例 | 涉及，需覆盖注册、签名、生命周期和 native context |

## 6. 软件设计

### 6.1 关键数据结构

#### OpImplDescriptor

Python registry 使用 `OpImplDescriptor` 描述一个实现类：

```python
@dataclass(frozen=True)
class OpImplDescriptor:
    descriptor_key: str
    op_type: str
    module_name: str
    class_name: str
    interfaces: List[str]
    cls: Type[Any]
    kernel_bindings: Mapping[str, KernelBinding]
```

`KernelBinding` 保存 backend 和未绑定普通函数。诊断需要源码位置时，从函数对象按需解析
`__code__.co_filename` 和 `__code__.co_firstlineno`。`to_bridge_dict()` 返回 bridge 需要的稳定字段，
输出 capability `interfaces` 字符串列表，不暴露 `cls` 或 Python callable。

#### PythonCustomOpIrMeta

Python 版本敏感的 bridge 使用 run 包公开头文件中 `GetRegisteredIrDef` 的正式函数签名，通过 `dlsym(RTLD_DEFAULT, "GetRegisteredIrDef")` 解析已经加载的 run 包公共符号，并将返回的 op type、输入、属性和输出信息复制到 bridge 私有的 `PythonCustomOpIrMeta` 中。元数据由 `PythonCustomOpBridgeHolder` 持有，不跨 runtime/bridge 回调传递 C++ 容器或私有 POD view。

这里采用运行时符号解析，是因为 `libge_runner.so`/`libge_runner_v2.so` 已依赖 `custom_op_runtime`，而 bridge 由 `custom_op_runtime` 动态加载；若 bridge 再直接链接 runner，会形成反向 SO 依赖。该方式仍以 run 包正式公共头文件约束函数签名和数据类型，只把符号绑定推迟到 bridge 加载后执行。

#### PythonCustomOpProto 与 PythonCustomOpAdapterDescriptor

C++ runtime 分别保存 owning proto 和 Adapter descriptor；Adapter descriptor 只保存实现 key：

```cpp
struct PythonCustomOpAdapterDescriptor {
  std::string op_type;
  std::string impl_descriptor_key;
  CustomOpCapabilityMask capabilities{0U};
};
```

#### PythonCustomOpAdapterCallbacks

bridge 向 runtime 注册 create/destroy/device execute/host execute/compile/declare_launch_args/serialize/
deserialize 回调。schema-bound 签名校验不是 C++ callback，而是 bridge 在注册 Adapter 前内部调用
`validate_op_impl_descriptor` 完成。`IsValid()` 要求 create/destroy 非空，并按 capability 校验对应
callback；声明 `kPortable` 时 `serialize` 和 `deserialize` callback 必须同时非空。

#### BorrowedEagerOpExecutionContext

native binding 保存 `gert::EagerOpExecutionContext *` 和共享 validity 标记。`_invalidate()` 会把 validity 置为 false，并让所有由该 context 派生的 borrowed runtime object 在后续访问时抛错。

#### BorrowedHostCpuOpExecutionContext

native binding 保存 `gert::HostCpuOpExecutionContext *` 和共享 validity 标记，复用 Eager context 的
输入/属性/输出借用生命周期规则；输入/属性/输出查询按 Eager 约定绑定为内部 `_get_*` 接口，公开面
只暴露 Host CPU 合法的输出查询、输出分配和 Ref 接口。

#### BorrowedAnnotatedArgsContext

native binding 保存 `gert::AnnotatedArgsContext *` 和独立 validity 标记。`declare_launch_args` 返回或抛异常后，`_invalidate()` 使 context、workspace 地址、kernel 参数 builder 及其派生 borrowed tensor 失效，并清空该 context 记录的逻辑辅流 ID。

该 view 额外持有 `std::vector<uint32_t> attached_stream_ids_`，记录本 context 通过 `request_attached_stream` 申请到的逻辑辅流 ID，作为 `add_launch` 的 `stream_id` 白名单。白名单是**必要非充分**条件：C++ 侧 `AddLaunchWithDependencies` 只校验 `stream_id != UINT32_MAX`，registry 归属的真正裁决在 `FinalizeDeclarativeAttachedStreams` 的 `registry->Contains()`；Python 白名单只为在消费 `args` 之前给出精确定位。单节点辅流数通常为个位数，故用线性查找而非 `std::set`。


#### BorrowedResourceUsageContext

独立源文件 `native_bindings/resource_usage_context_binding.cc`（与 `infer_meta_context_binding.cc` 同款组织方式），保存 `gert::ResourceUsageContext *` 和独立 validity 标记。公开面只有 `report_attached_stream(keys)`；7 个 tensor 访问器与 `_get_attrs` 一律为 `_get_*` 内部接口，供 `_bridge` 的 `_build_schema_inputs/outputs/attrs` 组装实参复用（这三个函数与 context 无关，只依赖 `_get_*` 命名约定，故无需新增组装逻辑）。

附加输入槽安全性：`ResourceUsageContext::GetInputTensor(index)` 以 `GetAdditionalInputStartIndex()` 为上界，collector 槽（`ResourceUsageInput::kCollector = 0`，位于计算输入之后）不会被 tensor 访问器读到。capsule 名 `"gert::ResourceUsageContext"` 做类型标签，防止跨 context 类型混淆。

Python 侧**不做任何去重或缓存**：union 去重、粘滞错误复核、模型属性写入、根/子模型聚合与 summary 合并全部在 C++ 侧完成。native 绑定先将空 key 交给 C++ 收集器记录错误，再抛出 `ValueError`；即使 Python 回调捕获异常，编译器也会通过 `HasError()` 拒绝本次编译。

### 6.2 关键技术与算法

- **插件发现**：复用 `ge._internal.plugin_loader`，按 `os.pathsep` 切分环境变量；文件按动态模块名导入，目录按一层 `.py` 文件和 package 导入。
- **artifact 选择**：复用 `python_artifact_utils` 和 `python_bridge_loader_utils`，按已加载 Python runtime key 匹配 `python_custom_op_artifacts`。
- **Kernel 收集**：`register_kernel` 在 class body 执行期间将尚未写入 namespace 的同名 `execute`
  按 backend 保存到 class-local collector；`register_op_impl` 在类创建完成后读取并移除 collector。
  未使用 `register_kernel` 的单个 `execute` 归一化为 device。
- **能力反射**：device kernel 映射为 `eager_execute`/`kEagerExecute`，host kernel 映射为
  `kHostCpuExecute`；`compile` 映射为公共的 `kCompilable` capability，不参与 device/host backend
  判断；`declare_launch_args` 和 `ArgsUpdater` 仍属于 device-only capability，继续映射为各自 capability；
  Portable 使用 `inspect.getattr_static` 静态解析成对的 `serialize`/`deserialize` 并映射为公共的
  `portable`/`kPortable`，拒绝 `staticmethod`/`classmethod` 和单边存在，同样不参与 backend 判断。
- **capability 过滤**：`CustomOpCast<T>()` 先识别 `CustomOpCapabilityProvider`，再按 bitmask 判断是否支持目标接口。
- **IR 实参组装**：bridge 在 descriptor 加载阶段通过 run 包公共接口查询 canonical IR 以校验签名，holder 创建时再次查询并持有运行期 IR 快照；runtime callback 按该快照的 IR 顺序读取 required/optional/dynamic 输入输出和 typed runtime attrs，分别构造 positional arguments 和 keyword arguments。
- **注册流程**：proto 延续现有 loader ownership；`CommitPythonCustomOpRegistrations()` 按
  `impl runtime entry -> backend creator` 顺序注册并返回状态。失败由上层 loader 调用
  `UnloadPythonCustomOps()` 统一清理；包含任一 device-only capability 的 descriptor 注册 `kDevice`
  creator，包含 `kHostCpuExecute` 的 descriptor 注册 `kHostCPU` creator；仅包含公共 capability 的
  descriptor 延续现有 `kDevice` anchor 兼容行为。
- **回调签名校验**：bridge 加载 descriptor 时调用 `validate_op_impl_descriptor` 一次性校验 schema-bound 签名，并在创建 holder 和业务 callback 之前完成。`execute` 校验总参数数量、输入的位置形式及已提供的类型注解，以及属性的 keyword-only 形式、名称和已提供的类型注解；`compile` 和 `declare_launch_args` 额外校验输出参数，三个 callback 都校验返回注解为 `None`。runtime callback 不再校验签名，但会检查实际返回值必须为`None`，校验状态也不进入 holder 生命周期。Portable 签名校验在 `register_op_impl` 装饰阶段由独立 validator `_portable.py` 完成，严格校验 `serialize(self) -> bytes` 和 `deserialize(self, data: bytes) -> None` 的参数数量、kind、注解和无参构造签名，不执行构造器。
- **Portable bytes 边界**：bridge `call_serialize` 校验返回值为非空 `bytes` 且长度不超过 `UINT32_MAX` 后复制到 C++ vector；`call_deserialize` 将 C++ buffer 复制为拥有自身存储的 Python `bytes` 后调用用户方法。每个方向只发生一次 Python/C++ `bytes` 复制，不使用 borrowed buffer 或 memoryview。长度上限校验抽取为独立 helper `_validate_portable_payload_length`，以避免在 UT 中分配 4 GiB 内存。
- **holder 生命周期**：C++ adapter 拥有 `PythonCustomOpImplHolder`，Python 侧 `_OP_IMPL_HOLDERS` 以 `instance_id` 保存实例；adapter 析构时销毁 Python holder。Portable 编译侧 `compile` 与 `serialize` 复用同一 holder；恢复侧新 holder 先 `cls()` 再 `deserialize()`，恢复后其他 capability 继续复用该实例。
- **上下文绑定**：schema-bound 回调使用 `ContextVar`（经 `_context_var_compat` 获取，见 3.3.4）建立动态作用域，`get_execute_ctx()`、`get_compile_ctx()` / `get_compile_platform_info()` 和 `get_declare_launch_args_ctx()` 读取对应绑定；token reset 支持嵌套调用后恢复外层 context。
- **上下文失效**：bridge 的 execute/compile/declare 调用都使用 `finally` 确保 context 失效，不依赖用户正常返回。

### 6.3 流程设计

#### 初始化加载流程

```text
入口 EnsureReady()
  -> custom_op::LoadCustomOps()
     -> OpLibRegistry::PreProcessForCustomOp()
     -> NeedLoadPythonCustomOps()
     -> LoadPythonCustomOps()
        -> ResolveLoadedPythonRuntimeKey()
        -> BuildPrebuiltBridgeLibraryCandidates()
        -> dlopen libge_python_custom_op_bridge.so
        -> set_artifact_config(native_module_path)
        -> load_and_get_op_descriptors()
        -> register_custom_ops(registrar)
        -> 注册 Python proto creator 并收集 canonical IR
        -> 调用 validate_op_impl_descriptor
        -> 注册 impl runtime entry 和 Adapter creator
```

#### PreRun 幂等补加载流程

```text
GraphManager::PreRun()
  -> custom_op::LoadPythonCustomOpsIfNeeded()
  -> OpsKernelManager::RefreshOpsKernelInfo()
```

该路径保证用户在初始化后才设置 Python custom op 路径时，刷新 ops kernel 信息前仍有一次幂等加载机会。

#### 执行回调流程

```text
CustomOpRegistry::CreateOrGetCustomOp(op_type)
  -> PythonCustomOpAdapter(desc)
  -> PythonCustomOpImplHolder(desc)
  -> callbacks.create(desc)
  -> bridge 解析 GetRegisteredIrDef 公共符号并查询 canonical IR
  -> bridge holder 保存 PythonCustomOpIrMeta；不再校验签名
  -> ge.custom_op._bridge.create_op_impl_holder(instance_id, descriptor_key)

PythonCustomOpAdapter::Execute(ctx)
  -> callbacks.execute(holder, ctx)
  -> _borrow_eager_op_execution_context(ctx_handle)
  -> bridge holder 构造 Python ir_meta
  -> ge.custom_op._bridge.call_execute(instance_id, "device", ir_meta, py_ctx)
  -> user_op.execute(*inputs, **attrs)
  -> py_ctx._invalidate()

PythonCustomOpAdapter::Execute(host_ctx)
  -> callbacks.host_cpu_execute(holder, host_ctx)
  -> _borrow_host_cpu_op_execution_context(ctx_handle)
  -> ge.custom_op._bridge.call_execute(instance_id, "host", ir_meta, py_ctx)
  -> backend=host 对应的 user_op.execute(*inputs, **attrs)
  -> py_ctx._invalidate()

PythonCustomOpAdapter::DeclareLaunchArgs(ctx)
  -> callbacks.declare_launch_args(holder, ctx)
  -> _borrow_annotated_args_context(ctx_handle)
  -> ge.custom_op._bridge.call_declare_launch_args(instance_id, ir_meta, py_ctx)
  -> user_op.declare_launch_args(*inputs, *outputs, **attrs)
  -> py_ctx._invalidate()

PythonCustomOpAdapter::Serialize(vector)
  -> HasCapability(kPortable)
  -> 校验 holder/callback/output vector
  -> buffer.clear()
  -> callbacks.serialize(holder, &vector)
  -> PythonCustomOpPybindBridge::Serialize
  -> acquire GIL
  -> ge.custom_op._bridge.call_serialize(instance_id)
  -> holder.instance.serialize()
  -> 校验 bytes/非空/UINT32_MAX
  -> copy bytes to vector
  -> GRAPH_SUCCESS / GRAPH_FAILED

PythonCustomOpAdapter::Deserialize(vector)
  -> HasCapability(kPortable)
  -> 校验 holder/callback/data/size，拒绝空 vector
  -> callbacks.deserialize(holder, vector.data(), vector.size())
  -> PythonCustomOpPybindBridge::Deserialize
  -> acquire GIL
  -> copy to Python bytes（拥有自身存储）
  -> ge.custom_op._bridge.call_deserialize(instance_id, data)
  -> holder.instance.deserialize(data)
  -> 校验 None result
  -> GRAPH_SUCCESS / GRAPH_FAILED
```

### 6.4 对子模块的修改

- `api/python/ge/ge/custom_op/`：新增 Python custom op API、registry、bootstrap、bridge helper、独立的 schema callback 签名校验模块、Portable 方法契约校验模块 `_portable.py` 和 native context binding。
- `api/python/ge/ge/runtime/`：提供 runtime tensor/shape/format 类型，供 custom op context 复用。
- `runtime/custom_op/`：bridge C ABI 升级为 v2（新增 Portable `serialize`/`deserialize` 回调，并在函数表末尾追加四个模型级 scope 恢复指针）；adapter 转发 Eager、Host CPU、Compile、AnnotatedArgs
  和 Portable `Serialize`/`Deserialize` 回调，canonical IR 由 bridge 通过 run 包公共接口获取并缓存。
- `inc/graph_metadef/graph/custom_op/`：新增 capability 和 cast helper。
- GE 初始化入口：在 `LoadCustomOps()` 前确保 Python runtime 尝试 ready；失败告警继续，由 Python custom op loader 在确有 Python 入口时再做 hard fail。
- `compiler/graph/manager/graph_manager.cc`：`PreRun()` 刷新 ops kernel 信息前幂等加载 Python custom op。

### 6.5 错误处理

#### 系统错误

- Python runtime 未加载或未初始化：存在 Python custom op 入口时 `LoadPythonCustomOps()` 返回失败。
- bridge/native artifact 缺失或 ABI 不匹配：候选项记录 warning，所有候选失败后返回失败。
- holder 创建失败：adapter 判定无效，执行路径失败。
- context 查询、输出分配或 workspace 分配失败：native binding 抛 `RuntimeError`。
- schema-bound descriptor 所需 canonical IR 收集失败：bridge 在 descriptor 加载/注册阶段返回失败，此时尚未创建 holder 或 callback context。
- schema-bound `execute`、`compile` 或 `declare_launch_args` 签名与 canonical IR 不匹配：`validate_op_impl_descriptor` 在 descriptor 加载/注册阶段抛 `TypeError`，业务 callback 不会执行。
- `compile`缺失canonical IR、返回非`None`或访问过期context：Python bridge/native binding抛异常并终止图编译。
- `declare_launch_args` 返回非 `None`、重复消费 `AnnotatedKernelArgs`，或输入输出实例平铺 index 越界：Python bridge/native binding 抛异常并终止编译。
- Portable holder 创建期构造器执行异常：holder 创建失败，adapter 判定无效，`Serialize`/`Deserialize` 返回 `GRAPH_FAILED`。
- Portable `serialize` 返回非 `bytes`、空 `bytes` 或长度超过 `UINT32_MAX`：Python 侧抛 `TypeError`/`ValueError`，bridge 转换为 `GRAPH_FAILED`。
- Portable `deserialize` 输入为空或长度非法的 C++ buffer：adapter/bridge 返回 `GRAPH_FAILED`。
- Portable `deserialize` 返回非 `None`：Python 侧抛 `TypeError`，bridge 转换为 `GRAPH_FAILED`。
- Portable `serialize`/`deserialize` 调用期间用户异常：callback 返回 `GRAPH_FAILED`，不重试，不 fallback。
- bridge ABI 版本不匹配：在 callback 注册前失败。

#### 接口错误

- `op_type` 非字符串或空字符串：`register_op_impl` 抛 `TypeError`。
- `register_kernel` backend 不是 `OpBackend` 枚举成员、装饰非 `execute` 或同一 backend 重复：
  在类注册阶段抛 `TypeError`。
- 多个同名 `execute` 混入未装饰实现，或 `register_kernel` 位于 `staticmethod`/`classmethod` 内层：抛
  `TypeError`，提示必须位于最外层。
- `register_op` 的 `op_type`、签名标注、属性默认值、`output_names` 或 `mutates_args` 不合法：抛 `TypeError` 或 `ValueError`。
- 被装饰对象不是 class 或是抽象 class：抛 `TypeError`。
- 实现 class 未提供任何受支持的可调用方法：抛 `TypeError`，错误信息列出支持的方法。
- 重复 `op_type` 或 `descriptor_key`：抛 `ValueError`。
- schema-bound `execute` 缺少 canonical IR：descriptor 加载/注册失败，尚未创建 callback context。
- `get_execute_ctx()` 在 schema-bound 回调外调用：抛 `RuntimeError`。
- `get_compile_ctx()` 或 `get_compile_platform_info()` 在 `compile` 回调外调用：抛 `RuntimeError`。
- `get_declare_launch_args_ctx()` 在回调外调用：抛 `RuntimeError`。
- borrowed view 过期后访问：抛 `RuntimeError`。
- Portable `serialize`/`deserialize` 只存在其中一个：`register_op_impl` 抛 `TypeError`，错误信息包含 op type 和缺失方法名。
- Portable 方法为 `staticmethod`、`classmethod`、不可调用属性，或签名包含额外参数、默认值、keyword-only 参数、`*args`、`**kwargs`，或缺少显式注解，或注解类型不是 `bytes`/`None`：`register_op_impl` 抛 `TypeError`，错误信息包含 op type、方法名和具体规则。
- 注册类 `cls()` 需要实参：`register_op_impl` 抛 `TypeError`，指出必须无参构造。

## 7. 安全检查

### 7.1 编码军规

实现遵循现有 Python pass 和 GE runtime 风格：

- Python 内部模块以下划线命名，不作为用户 API。
- C++ loader 不在基础图结构中引入 Python 依赖。
- 资源释放有明确 owner：adapter 管 holder，bridge 管 Python module state，loader 管 SO handle。

### 7.2 编码检查项

| 检查项 | 检查项说明 | 是否涉及 |
|--------|------------|----------|
| 资源生命周期管理 | Python 解释器、bridge SO、native module、holder 和 borrowed context 都有进程级或回调级生命周期 | 涉及 |
| 是否创建新线程 | 当前实现不创建新线程 | 不涉及 |
| 内存安全 | context/tensor borrowed view 通过 shared validity 防止回调外继续访问 | 涉及 |
| 日志频率 | loader/注册阶段日志为低频；执行高频路径只在错误时记录 | 涉及 |
| 环境变量 | 复用 `ASCEND_CUSTOM_OPP_PATH`，不新增产品级开关 | 涉及 |

## 8. 兼容性检查

- 原有普通 class 的单个未装饰 `execute` 继续隐式注册为 device；显式 host 或多 backend 使用
  `register_kernel`，不在 host/device 间 fallback。
- C++ custom op 原有 `dynamic_cast` 语义通过 `CustomOpCast<T>()` 对普通 C++ op 退化保持兼容。
- 不改变 OM 格式，老 OM 在新版本下仍按原有 custom op 分区和 registry 逻辑加载。
- 新 OM 的 `PYTHON_CUSTOM_OPS` 分区（分区类型 27）不被老版本识别，不能假设在老版本上复现 Python custom op 执行能力。
- 新 OM 携带 `_custom_task_args_mode`、AnnotatedArgs `args_format` 和 Python 实现源码快照；新运行时以显式模式为第一事实来源。只有没有该属性的旧 OM 才先查询 registry，再按非空 `args_format` 兼容兜底。
- Python custom op 依赖运行环境中匹配版本的 `ge_py`、bridge/native SO 和 Python ABI。
- callback POD 增加 Host CPU 函数指针后 bridge ABI 升级到 v2；本特性新增的 Portable `serialize`/`deserialize` 函数指针与函数表末尾四个模型级 scope 恢复指针（Python 源码打包进 OM 的加载侧恢复）并入 **v2 而不递增版本号**——现存 v2 bridge SO 仅在开发/测试环境与加载侧头文件同批构建；不同 ABI 版本的 artifact 不混用，加载侧精确匹配。
- callback POD 末尾追加 `declare_resource_usage`，bridge ABI **仍为 v2**（v2 尚未商发，同一未商发世代内的字段演进不递增计数）；artifact 仍按同批构建、整体替换、重启生效管理，run 包内全部 Python tag 的 custom-op native wheel 必须同批重建。未实现 `declare_resource_usage` 的既有 Python 算子**无需修改**：`CustomOpCast<ResourceUsageReporter>` 返回空指针 → 跳过 → 不写模型属性 → OM 产物字节级零变化。
- 老 run 包遇到 `"resource_usage"` 接口时 `ParseInterfaces` **严格失败**并打印 `Unsupported python custom op interface[resource_usage]`，不静默跳过，避免统计漏计被误认为"该算子无需辅流"。
- `add_launch` 返回类型由 `None` 变为 `int`：**恒返回有效 token**，省略 / `None` / `[]` 三者等价。属**放宽型**变化——仓库内 3 处 example 调用（`python_compilable_add_custom.py:242`、online `annotated_add_custom.py:183`、offline `:169`）全部以语句形式忽略返回值，故既有算子不受影响；`stream_id` 校验同为放宽型，不影响任何原本成功的调用。C++ 两参重载保留不动（metadef 对外接口，受 P-1 零改动约束），仅 Python 绑定不再调用它。
- `ASCEND_CUSTOM_OPP_PATH` 已是既有环境变量，新增 Python 文件/包识别不会影响没有 Python 入口的 C++ OPP 路径。
- 没有 `serialize`/`deserialize` 的 Python 类行为不变；同时存在合法配对方法的普通类新增 `portable` capability，属于预期新增行为。只存在单边同名方法的类由过去可能被忽略变为注册失败，以避免不可恢复状态。
- `portable` 可与 `eager_execute`、`host_cpu_execute`、`compilable`、`annotated_args` 等 capability 组合，其他接口签名和行为不变。
- Portable 接口不改变模型缓存 key；源码快照与 Portable 状态分别写入 `PYTHON_CUSTOM_OPS`（新增分区类型 27）与既有 `CUSTOM_OPS` 分区，加载期由对应恢复通路还原，见 `docs/zh/design/features/so_in_om.md`。

### 8.1 Python 版本发布与 fallback 兼容策略

Python custom-op 的版本发布目标与 Python pass 保持一致，采用“主 wheel + Python 版本 native 子 wheel + runtime fallback + pip 自动选择 + 多版本构建流水线”的模式。

当前仓内已完成 runtime/custom-op fallback 的代码接入：主 wheel 会携带两类 fallback 资源，Python 侧 native loader 和 C++ custom-op bridge loader 均按“匹配的预编译 artifact 优先、未命中后按当前 Python runtime 生成并加载”的顺序执行。多版本 native wheel 的实际生成数量仍取决于构建环境中可用的 Python 解释器，需由 CI 矩阵产物进一步确认，不能仅凭单一环境的配置完成度判定全部版本已构建。

#### 8.1.1 Python 版本矩阵

正式支持的 Python tag 为：

- `cp39`
- `cp310`
- `cp311`
- `cp312`
- `cp313`
- `cp314`

主 wheel 只包含纯 Python 代码，不能内置某个构建环境的默认 native artifact。每个 Python minor version 单独生成 native wheel，wheel tag 由标准 `bdist_wheel` 产生。构建矩阵沿用 Python pass 的实现策略：构建工具自动探测可用解释器，当前环境缺少某个版本时允许该版本跳过，其它可用版本继续生成；构建结果必须记录实际生成和跳过的 Python tag。

构建工具统一使用 `python_pass_native_build/build_python_native_matrix.py` 和 `build_python_native_wheel.py`。CMake 为 pass/runtime/custom-op 分别生成 `--component-config`，将 target、源码、artifact、wheel 元数据、manifest ABI 字段和是否链接 Python 传入通用构建工具；Python 脚本不再维护三类组件的静态配置。三类 native wheel 共用构建流程，但仍独立构建和发布。

#### 8.1.2 wheel 拆分和 runtime 归属

建议的发布产物如下：

```text
ge_py-<version>-py3-none-any.whl
ge_py_runtime_native-<version>-cpXY-<platform>.whl
ge_py_pass_bridge-<version>-cpXY-<platform>.whl
ge_py_custom_op_bridge-<version>-cpXY-<platform>.whl
```

其中：

- `ge_py` 主 wheel 仅承载 Python API、registry、bootstrap、loader 和 fallback 资源。
- `ge_py_runtime_native` 只承载 `_ge_runtime_native.so`，由 runtime 模块负责构建、版本选择、ABI 校验、缓存和 fallback codegen。
- `ge_py_custom_op_bridge` 承载 `libge_python_custom_op_bridge.so` 和 `_ge_custom_op_native.so`，由 custom-op 模块负责构建和选择。
- `ge_py_pass_bridge` 的内容和职责保持现有 Python pass 设计不变，但安装时与 runtime native wheel 共用同一个 Python 环境。

runtime ABI 与 custom-op bridge ABI 独立维护，manifest 分别校验；二者不要求 ABI 数值一致，也不要求同批升级。custom-op bridge 与 `_ge_custom_op_native.so` 仍属于同一 custom-op artifact set，必须使用同一 Python tag、平台和兼容协议。

run 包可以携带多个 Python tag 的 native wheel。安装脚本通过 `--find-links` 和包名交给 pip 选择当前解释器匹配的 wheel，不应把所有不兼容 wheel 的路径同时作为安装参数传入。卸载、升级和回滚需要同时覆盖 runtime、pass 和 custom-op 的 native wheel，但不能删除仍被其它模块使用的 runtime wheel。

#### 8.1.3 artifact 目录

预编译和 fallback 编译完成后的最终 artifact 目录继续按模块分开：

```text
ge/runtime/python_runtime_artifacts/<python_tag>-<platform>/
ge/passes/python_pass_artifacts/<python_tag>-<platform>/
ge/custom_op/python_custom_op_artifacts/<python_tag>-<platform>/
```

目录下的 manifest 只描述本模块的 artifact set 和 ABI。runtime 与 custom-op 不共用最终 `.so` 目录，避免 selector、loader 和独立 ABI 之间产生隐式耦合。

#### 8.1.4 fallback 责任和调用顺序

fallback 仍遵循“预编译 artifact set 优先，未命中时运行时生成”的策略。模块职责如下：

1. `ge.runtime._native` 负责查找或生成 `_ge_runtime_native.so`，并将产物写入 `ge/runtime/python_runtime_artifacts/<python_tag>-<platform>/`。
2. `ge.custom_op._native` 或 custom-op bridge loader 在加载自身 native/bridge 前，调用 runtime 的内部 ensure 机制，确保 runtime native 已经可用。
3. custom-op fallback 只生成 `libge_python_custom_op_bridge.so` 和 `_ge_custom_op_native.so`，写入 `ge/custom_op/python_custom_op_artifacts/<python_tag>-<platform>/`，不复制 runtime 的源码和构建逻辑。
4. runtime fallback 资源和 custom-op fallback 资源分别放在 `ge/runtime/fallback_codegen/` 与 `ge/custom_op/fallback_codegen/`；构建中间文件可以共用临时工作目录，但最终产物和 manifest 必须分别发布。

Python 侧代码入口：custom-op 与 pass 的 C++ bridge loader 分别通过模块名 `ge.custom_op.fallback_runtime` 和 `ge.passes.fallback_runtime` 调用 `run_fallback_codegen()`；`ge.runtime.fallback_runtime` 为对称保留的模块级入口，供未来潜在的 C++ 调用方按名解析。公共的 fallback 编译引擎位于 `ge/_internal/fallback_runtime.py`，公共的加载决策（预置 artifact → fallback 逐级尝试、失败诊断）位于 `ge/_internal/native_loader.py`；均只接受通过 manifest 校验（Python tag、平台 tag、ABI）的 artifact。custom-op fallback 生成前显式确保 runtime native 已加载，避免重复维护 runtime 的构建逻辑。

custom-op 对 runtime 的要求是依赖关系，不是所有权关系。若 runtime fallback 成功而 custom-op fallback 失败，runtime artifact 可以保留；custom-op loader 必须清理自身未完成的临时产物，并返回清晰错误。

嵌入 fallback 的源码与头文件构成一个自包含编译单元，现场编译只能看到打包期物化的源码树与安装包的 `include`、`pkg_inc`。因此它们引用的 GE 私有头必须同步登记到 `api/python/ge/CMakeLists.txt` 的 `GE_PYTHON_CUSTOM_OP_BRIDGE_*_HEADERS` 清单，include 写法必须与 `gen_fallback_resources.py` 的物化目录一致；该 include 闭包由 `tests/ge/ut/ge/graph/pyge_tests/python_native_packaging_test.py` 中的 `FallbackIncludeClosureTest` 静态校验。

#### 8.1.5 运行时选择和兼容校验

- Python 侧和 C++ 侧均以当前进程实际 Python runtime key 为版本选择依据，不使用外层 launcher Python 版本替代当前进程版本。
- runtime、pass、custom-op 各自按 Python tag、平台和自身 ABI 选择 artifact。
- bridge 加载后再次校验当前进程 Python 版本，发现不一致时直接失败，不能在同一进程中拉起另一套 CPython minor version。
- 缺少匹配 native wheel 时，优先尝试对应模块自己的 fallback；fallback 不可用时，custom-op 只在确实存在 Python custom-op 入口时报告失败，不影响没有 Python custom-op 的 C++ 路径。

#### 8.1.6 版本兼容测试要求

至少需要在每个可用 Python tag 下验证：

- 主 wheel、runtime native wheel、custom-op native wheel 的离线安装和 pip 自动选择；
- `import ge.runtime`、`import ge.custom_op` 以及 native 类型加载；
- Python custom-op 的 `execute`、`compile`、`infer_meta`、`declare_launch_args` 回调；
- runtime 预编译/custom-op fallback、runtime fallback/custom-op 预编译的组合场景；
- 嵌入 fallback 源码与嵌入头的 GE 私有头 include 闭包与打包清单一致（静态校验，不依赖 CANN 安装与编译器）；
- Python tag、平台、runtime ABI、custom-op ABI 不匹配时的错误和回滚；
- 在线执行、离线 atc 编译、AnnotatedArgs 地址刷新和 RT2 动态 Shape 场景。

## 9. DT 设计

### 9.1 测试边界

- Python API 测试入口：`ge.custom_op`、`ge.custom_op.proto`、`ge.custom_op._bridge`、`ge.custom_op.bootstrap`。
- Native context 测试入口：Eager/Compile/AnnotatedArgs borrowed context、`AnnotatedKernelArgs` 和 launch info 方法。
- C++ 测试入口：`CustomOpCast<T>`、`PythonCustomOpAdapter`、`AnnotatedKernelArgs`、`CustomTaskInfo`、`LoadPythonCustomOps()` 和 `LoadCustomOps()`/`UnloadCustomOps()`。
- Portable 测试入口：`register_op_impl` Portable 签名校验、holder `_bridge.call_serialize`/`call_deserialize`、adapter `Serialize`/`Deserialize` 转发。
- 端到端样例入口：`examples/custom_op/annotated_args_refresh_add_custom/online/python/run.sh` 和 `examples/custom_op/annotated_args_refresh_add_custom/offline/python/run.sh`。

### 9.2 测试设计

| 测试类别 | 关键测试项 | 测试方法 | 用例类型 |
|----------|------------|----------|----------|
| 功能 | legacy device、host-only、device+host、重复/非法 backend、未装饰混用及分派 | Python pytest | UT |
| 功能 | 原型签名解析、默认值、`mutates_args`、幂等与冲突注册 | Python pytest | UT |
| 功能 | schema-bound required/optional/dynamic 输入和 typed attrs 组装、`get_execute_ctx()` 作用域 | Python pytest fake context | UT |
| 功能 | descriptor 加载阶段的 schema-bound `execute` 输入/属性签名校验、输出/返回兼容，以及 runtime callback 不重复校验 | Python pytest fake context | UT |
| 功能 | descriptor 加载阶段的 schema-bound `declare_launch_args` 签名校验，以及 runtime 输入输出/属性组装、返回值校验、实例平铺 index 及 builder 消费语义 | Python pytest fake/native context | UT |
| 功能 | `compile` 的 schema-bound 输入输出属性组装、签名校验、编译上下文和平台信息查询、返回值及 context 失效语义 | Python pytest fake/native context | UT |
| 功能 | `get_execute_ctx()` / `get_declare_launch_args_ctx()` 回调内访问、异常清理和嵌套调用恢复 | Python pytest | UT |
| 功能 | bridge descriptor 获取、holder 创建/销毁、不可调用方法拦截和 context 失效 | Python pytest | UT |
| 功能 | canonical IR 查询缓存、bridge ABI 和 adapter device/host execute、declare/infer-meta、portable 转发 | C++ gtest | UT |
| 功能 | 编译期第 N 个输出失败、返回数量不匹配时原始输出元信息不变，以及 dynamic/required 多输出完整提交 | Graph Metadef gtest | UT |
| 功能 | Python infer-meta 使用真实 RT2 InferShape kernel，并通过 native RuntimeAttrs 读取 12 类属性 | C++/Python 联合回调 | ST |
| 功能 | capability bitmask 和 `CustomOpCast<T>()` 行为 | C++ gtest | UT |
| 功能 | loader 在无 Python 入口时跳过，有入口时加载 bridge | C++ gtest / stub | UT |
| 功能 | Portable 配对方法、签名校验、无参构造校验、`portable` capability 生成与组合 | Python pytest | UT |
| 功能 | Portable `serialize` 返回 `bytes` round-trip、`deserialize` 状态恢复、holder identity 和重复调用确定性 | Python pytest | UT |
| 边界 | Portable 空 `bytes`、`bytearray`、`memoryview`、`UINT32_MAX` 边界和超长模拟 | Python pytest fake length helper | UT |
| 可靠性 | Portable 用户异常、holder/callback/data 为空、非 `None` 返回、ABI 版本不匹配 | Python/C++ gtest | UT |
| 安全 | Portable 日志不包含 payload 和脚本内容 | Python/C++ gtest | UT |
| 兼容性 | C++ custom op 裸能力继承仍可正常 cast | C++ gtest | UT |
| 特性交叉 | 在线 PreRun 加载后刷新 ops kernel info | GE 图执行相关测试 | UT/ST |
| 样例 | Python `register_op`/`infer_meta`/`register_op_impl`、Ascend C kernel 的 schema-bound 在线执行，以及 AnnotatedArgs 离线编译后不执行编译期回调的地址刷新执行（加载期从 OM 内嵌源码恢复，进程需具备 Python 运行时） | `annotated_args_refresh_add_custom/{online,offline}/python` | ST/真机 |

### 9.3 测试框架设计

- Python UT 放在 `tests/ge/ut/ge/graph/pyge_tests/`，通过 fake context 避免依赖设备。
- C++ UT 使用现有 GE gtest 框架，对 runtime registry 和 loader 外部依赖打桩。
- ST 复用 custom op 样例目录，在真实 CANN 环境下验证 kernel load、graph build、session run 和输出元信息。

## 10. 设计文档检查结果

- [x] 跨特性交叉影响：已按 `cross_feature_check.md` 分析静态 shape、动态 shape、动态 shape 静态子图、离线 atc 和在线框架适配场景。
- [x] 关键特性设计原则：已加载 `rt2_runtime.md`、`known_shape_runtime.md` 和 `graph_metadef.md`。方案不修改 RT2 lowering 数据、不修改 DavinciModel 接口、不改变 graph 基础结构语义。
- [x] 模板章节覆盖：已覆盖简介、总体概述、功能需求、非功能需求、性能、接口设计、软件设计、安全检查、兼容性检查和 DT 设计。
