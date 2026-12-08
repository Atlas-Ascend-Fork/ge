# SO in OM 特性说明

## 1. 特性概述
在昇腾 AI 处理器生态中，算子（Operator）的实现以动态链接库（.so）形式存在。传统部署模式下，用户需要：

1. **在目标机器上安装完整的 OPP（Operator Primitive Package）算子包**，包含数百个 .so 文件
2. **确保编译环境和运行环境的算子包版本严格一致**
3. **管理复杂的环境变量路径**（`ASCEND_OPP_PATH`）指向算子库位置

上述方式存在以下限制：

- **部署复杂度高**：每个推理节点都要安装庞大的算子包，容器化部署时镜像体积巨大
- **版本匹配困难**：编译时使用的算子版本与运行时不一致会导致推理失败，且错误难以定位
- **动态 shape 场景下的运行时编译依赖**：未知 shape 的模型在运行时需要动态生成 tiling 参数，这依赖编译期的算子实现 so

### 1.2 特性简介

**SO in OM** 特性将模型依赖的算子 .so 文件直接打包进 .om（Offline Model）文件中，使模型文件自包含所有运行时需要的算子代码，无需外部算子包即可加载执行。

该特性采用**按需打包**策略——通过编译期的依赖分析，仅打包模型实际使用到的算子，避免不必要的体积开销。

## 2. 整体架构

```mermaid
graph TB
    subgraph "编译期 (ATC/GeGenerator)"
        A[用户 Graph] --> B[图编译流水线]
        B --> C[算子编译]
        C --> D[生成 TaskDef]
        D --> E{检查依赖的 SO}
        E -->|SpaceRegistry| F[收集 tiling/infer shape so]
        E -->|OpMasterDevice| G[收集 op_master_device so]
        E -->|Autofuse| H[收集 autofuse so]
        E -->|CustomOp| H2[收集 custom op so]
        F --> I[OpSoStore 打包]
        G --> I
        H --> I
        H2 --> I
        I --> J[写入 OM 文件的 SO_BINS 分区]
    end

    subgraph "OM 文件结构"
        J --> K[ModelFileHeader]
        K --> L[MODEL_DEF 分区]
        K --> M[WEIGHTS_DATA 分区]
        K --> N[TBE_KERNELS 分区]
        K --> O[SO_BINS 分区]
        K --> P[TILING_DATA 分区]
        K --> P2[CUSTOM_OPS 分区]
    end

    subgraph "运行时 (ModelManager)"
        O --> Q[ModelHelper::LoadOpSoBin]
        Q --> R[OpSoStore::Load 解析]
        R --> S{按 SoBinType 分类}
        S -->|SpaceRegistry| T[注册到 OpImplSpaceRegistry]
        S -->|OpMasterDevice| U[加载到 built_in/cust_op_master<br/>_so_names_to_bin_]
        S -->|Autofuse| V[guard_check.so 还原为 _guard_check_so_data<br/>其余写入 bin_file_buffer ext 属性]
        S -->|CustomOp| V2[加载到 CustomOpSoLoader]
        T --> W[模型执行时动态调用]
        U --> W
        V --> W
        V2 --> W
    end
```

### 2.1 OM 文件分区结构

SO in OM 特性在 OM 文件格式中新增了独立的分区类型 `SO_BINS`：

| 分区类型 | 用途 | 与 SO in OM 的关系 |
|---------|------|-------------------|
| `MODEL_DEF` | 模型定义（图结构、算子属性） | 包含 `so_in_om_flag` 标记位 |
| `WEIGHTS_DATA` | 模型权重数据 | 独立 |
| `TBE_KERNELS` | TBE 算子二进制 | 与 SO_BINS 互补 |
| `SO_BINS` | 算子 .so 文件集合 | SO in OM 的核心载体 |
| `TILING_DATA` | 预计算的 tiling 参数 | 与 SpaceRegistry SO 配合使用 |
| `CUSTOM_OPS` | 自定义算子实例序列化数据 | 与 SO_BINS 中 kCustomOp 类型 SO 配合使用 |
| `PYTHON_CUSTOM_OPS` | Python 自定义算子的源码 artifact + descriptor manifest（去重、deterministic bytes） | **可选分区**，与 `SO_BINS` 互斥承载 Python 算子（Python 算子不打包任何 SO，由 `FrameworkHostedOp` 标记跳过 SO 收集）；由被图使用且源码可定位的 Python 算子触发，无声明开关。 |

### 2.2 静态 ATC Autofuse SO 裁剪

离线静态 ATC 默认格式 OM 在保存阶段自动检查每个 Autofuse 节点。只有静态任务、`TBE_KERNELS` 中的 kernel 和 `TILING_DATA` 资源都已就绪的节点才跳过对应 Host SO。动态模型、动态 tiling 依赖、未确认完整资源的节点及双执行体模型继续收集 SO。多个节点共享同一路径时，只要存在需要 SO 的节点就保留该路径。guard SO 按现有逻辑单独保留。

模型保存过程中可能多次收集依赖，裁剪意图保存在根模型中供后续收集使用。节点记录实际裁剪标记，v2 lowering 缺失对应 SO 时提示使用静态加载路径。重打包时只从内存中的 Autofuse SO 补入仍需保留的路径，缺失的保留项从文件加载，guard SO 单独保留。此裁剪默认开启，无需额外环境变量。设备 kernel、tiling 数据和任务继续使用现有 OM 分区及加载路径。

### 2.3 四种 SO 类型

GE 将需要打包的 SO 分为四类，每种对应不同的使用场景和生命周期：

```mermaid
graph LR
    subgraph "SoBinType 枚举"
        A[kSpaceRegistry = 0] -->|bit 15| B[0x8000]
        C[kOpMasterDevice = 1] -->|bit 14| D[0x4000]
        E[kAutofuse = 2] -->|bit 13| F[0x2000]
        E2[kCustomOp = 3] -->|bit 12| F2[0x1000]
    end

    subgraph "用途"
        B --> G[RT2 动态 shape<br/>infer shape / tiling so]
        D --> H[设备端 tiling so<br/>op_master_device]
        F --> I[Autofuse 融合算子 so<br/>离线保存和加载]
        F2 --> I2[PortableOp 自定义算子 so<br/>离线保存和加载]
    end

    subgraph "触发条件"
        G --> J[动态 shape 模型<br/>或 _static_to_dynamic_softsync_op]
        H --> K[TaskDef 中存在<br/>PREPROCESS_KERNEL 类型任务]
        I --> L[图节点包含<br/>bin_file_path 属性<br/>或 _guard_check_so_data 非空]
        I2 --> L2[图中存在 CustomOpRegistry<br/>可识别的自定义算子<br/>不含 FrameworkHostedOp]
    end
```

`so_in_om_flag` 是一个 `uint16_t`，每个 bit 位表示一种 SO 类型是否启用，支持组合使用多种 SO 类型（如 `0xC000` 表示同时包含 SpaceRegistry 和 OpMasterDevice）。

## 3. 编译期：SO 打包流程

### 3.1 触发时机

SO 打包发生在 `GeGenerator` 生成离线模型的流程末尾。关键入口点：

**文件路径**: `compiler/api/generator/ge_generator.cc`

```
GenerateOfflineModel()
  └── GenerateModel()
        └── impl_->SaveRootModel()
              └── ModelHelper::SaveToOmRootModel()            (model_helper.cc)
                    └── SaveRootModelPartitions()             (model_helper.cc)
                          ├── SaveSoStoreModelPartitionInfo()  ← SO 打包入口 (model_helper.cc)
                          └── SaveCustomOpsPartition()         ← 自定义算子分区 (model_helper.cc)
```

`SaveSoStoreModelPartitionInfo()` 与 `SaveCustomOpsPartition()` 由保存模式门控：静态 shape 为 `is_offline_ || has_embedded_custom_so`，动态 shape 为 `is_offline_ || has_asc_node || has_embedded_custom_so`。因此存在两条产出 OM 的路径：

| 路径 | 入口 | 保存模式 | SO 打包时机 |
|------|------|----------|-------------|
| atc 命令 | `GenerateOfflineModel()` | `is_offline_ = true` | 编译末尾一次性写入 |
| ACL 接口 | `aclgrphBuildModel()` → `GenerateOnlineModel()`；`aclgrphSaveModel()` → `RestoreCustomOpRegistryForRepack()` + `ModelHelper::PackSoToModelData()` | 在线导出 `is_offline_ = false`，落盘重打包置 `true` | 在线导出不写 SO，落盘重打包阶段补写 |

### 3.2 检测阶段：CheckAndSetNeedSoInOM

在打包之前，系统需要判断模型是否需要打包 SO，以及需要打包哪些类型的 SO。

**文件路径**: `base/common/model/ge_root_model.cc`

检测逻辑分为四个独立的检查函数：

#### 3.2.1 CheckAndSetSpaceRegistry

**触发条件**：
- 模型包含动态 shape（`ATTR_NAME_DYNAMIC_SHAPE_PARTITIONED` 为 true 或 `GetGraphUnknownFlag()` 为 true）
- 模型包含 `_static_to_dynamic_softsync_op` 类型的算子

**说明**：动态 shape 模型在运行时需要动态计算 tensor 的内存布局和 tiling 参数，这些计算逻辑由 SpaceRegistry 中的 .so 提供。打包后，运行时无需从外部 OPP 路径加载。

#### 3.2.2 CheckAndSetOpMasterDevice

**触发条件**：遍历所有 TaskDef，如果发现 `MODEL_TASK_PREPROCESS_KERNEL` 类型的任务，且其 `kernel().so_name()` 非空。

**说明**：`PREPROCESS_KERNEL` 是算子在设备端执行前的预处理逻辑（如 tiling 计算），需要对应的 .so 提供实现。这些 so 通常位于 `/op_impl/ai_core/tbe/op_master_device/lib/` 路径下。

#### 3.2.3 CheckAndSetAutofuseSo

**触发条件**：
- 图节点包含 `bin_file_path` 属性
- 根图 `_guard_check_so_data` 属性非空（ge_root_model.cc）

**说明**：`CheckAndSetAutofuseSo()` 收集仍需保留的 `bin_file_path`；仅在开启静态裁剪且任务、kernel 和非空 tiling 数据齐备等条件满足时跳过节点，任何节点需要共享路径时仍保留。根图 `_guard_check_so_data` 非空时同样设置 kAutofuse 标志位，确保 guard 数据随模型保存和加载。

#### 3.2.4 CheckAndSetCustomOpSo

**触发条件**：图中存在当前 `GeRootModel` 持有的 `CustomOpRegistry` 能识别的自定义算子（不要求实现 `PortableOp` 接口，但排除实现由框架承载的算子，见下方例外）。

**说明**：SO 打包资格与 `PortableOp` 能力解耦。凡图中使用的已注册自定义算子，其实现 SO 均会收集打包。`PortableOp` 仅决定该算子是否额外携带 `CUSTOM_OPS` 分区序列化数据，两者为正交维度；PortableOp 与非 PortableOp 算子可混合使用。编译期（atc 与 ACL 共用）由 `GraphBuilder::Build()` 把进程级全局 `CustomOpRegistry` 绑定到当前 `GeRootModel`，即编译期的“模型级 registry”就是全局 registry。后续自定义算子 SO 收集和 `CUSTOM_OPS` 分区序列化均通过 `ge_root_model->GetCustomOpRegistry()` 访问自定义算子，保存流程不再直接访问 `CustomOpFactory`。

本文所称“已有 OM 重新打包”专指 `aclgrphSaveModel()` / `aclgrphBundleSaveModel()` 对 `aclgrphBuildModel()`（或 `GeSession::GetCompiledModel()`）产出的内存 OM 缓冲区做的落盘重打包；GE 不提供读取磁盘 .om 文件再写回的接口。模型保存与运行时加载都不回退到进程级全局 registry：模型未携带 custom op registry 时仅跳过 custom op 分区处理。**唯一例外**在 compiler 层的重打包入口（`compiler/api/aclgrph/ge_ir_build.cc` 的 `RestoreCustomOpRegistryForRepack()`）：这两个接口的入参 `ModelBufferData` 只能同进程传递，必然来自本进程的在线编译，因此当模型未携带 `kCustomOp` 类型 SO 时，把 registry 恢复为编译期使用的进程级全局 registry——等价于 atc 在编译末尾收集 SO；模型已自带 `kCustomOp` SO 时保持模型级 registry。`ModelHelper` 与运行时加载路径不受影响。

**例外：实现由框架承载的算子（`FrameworkHostedOp`）**：Python 自定义算子的实例是框架库 `libcustom_op_runtime.so` 中的 `PythonCustomOpAdapter`，其实现体是 `ASCEND_CUSTOM_OPP_PATH` 下的 Python 源码加上 GE 安装目录下的 bridge 产物，并不存在可独立交付的算子实现 so。这类算子继承标记接口 `FrameworkHostedOp`（`inc/graph_metadef/graph/custom_op/framework_hosted_op.h`），`CollectCustomOpSo()` 识别后直接跳过：既不参与同架构下基于 `dladdr` 的路径收集，也不置位 `has_custom_op`，因此交叉编译下不会因它去 `ASCEND_CUSTOM_OPP_PATH` 收集 so（否则会误打包只含算子原型、不导出 pull creator ABI 的 proto so）。若不跳过，`dladdr` 会解析到框架库自身并被打进 SO_BINS；而加载期 `CustomOpRegistryBuilder` 需要从每个 kCustomOp so 中 dlsym `GetRegisteredCustomOpCreatorAbiVersion` / `GetRegisteredCustomOpCreatorNum` / `GetRegisteredCustomOpCreators` 三个符号（只有静态链接 `custom_op_registry_static` 的算子 so 才导出，产品版 libgraph.so 以 hidden 可见性编译），必然报 `pull creator ABI symbols are incomplete` 并导致整个 OM 加载失败。Python compile 类算子的离线执行不受该跳过影响：compile 回调在编译期已把 kernel 固化进 OM，执行期不需要自定义算子实例。

**交叉编译场景**（ge_root_model.cc）：`CheckAndSetCustomOpSo()` 通过 `IsCrossCompileTarget()` 判断目标环境与编译环境是否不同（比较 OS 和 CPU 架构）。非交叉编译时，通过 `dladdr` 从自定义算子实例虚表解析实际 SO 路径，并用 `CheckSoArchMatchesTarget()` 进行 ELF 架构校验；交叉编译时跳过本机 SO 收集，改为调用 `CollectCustomOpSoFromCustomOppPath()` 从 `ASCEND_CUSTOM_OPP_PATH` 环境变量指向的目标环境算子包目录收集 SO，同样经过 `CheckSoArchMatchesTarget()` 校验 ELF 架构与目标 CPU 匹配。

### 3.3 收集阶段：LoadAndStoreOppSo

确定需要打包的 SO 类型后，`ModelHelper` 调用 `LoadAndStoreOppSo()` 将 .so 文件从磁盘加载到内存中的 `OpSoStore` 对象。

**文件路径**: `base/common/helper/model_helper.cc`

```
SaveSpaceRegistrySoBin()
  └── GetSoBinData(cpu, os)  ← 根据编译主机环境获取对应的 so
  └── LoadAndStoreOppSo()

SaveOpMasterDeviceSoBin()
  └── LoadAndStoreOppSo(ge_root_model->GetOpMasterDeviceSoSet())

SaveAutofuseSoBin()  (model_helper.cc)
  ├── 处理 _guard_check_so_data 属性 → 生成 guard_check.so OpSoBin
  ├── 处理 bin_file_buffer ext 属性 → 同步已有 OpSoBin
  └── LoadAndStoreOppSo(ge_root_model->GetAutofuseSoSet())

SaveCustomOpSoBin()  (model_helper.cc)
  └── LoadAndStoreOppSo(ge_root_model->GetCustomOpSoSet(), SoBinType::kCustomOp)
```

SpaceRegistry SO 的文件名会嵌入编译主机的 OS 和 CPU 信息（如 `_linux_x86_64` 后缀），因为 tiling/infer shape 逻辑在主机端执行，需与编译环境匹配。

`SaveAutofuseSoBin()` 将根图 `_guard_check_so_data` 包装为 `guard_check.so`。已有 OM 重新打包时检查 `bin_file_buffer`：开启裁剪后仅同步仍需保留的 Autofuse 路径和 guard，未在内存中找到的保留路径从文件加载；未开启裁剪时沿用原有同步行为。

### 3.4 序列化阶段：OpSoStore::Build

**文件路径**: `base/common/op_so_store/op_so_store.cc`

`OpSoStore` 将多个 .so 文件序列化为连续的内存块，写入 OM 文件的 `SO_BINS` 分区。二进制格式如下：

```
┌─────────────────────────────────────────┐
│ SoStoreHead (4 bytes)                   │
│   so_num: uint32                        │  ← SO 文件总数
├─────────────────────────────────────────┤
│ SoStoreItemHead (16 bytes)              │  ← 第 1 个 SO 的头
│   magic:       0x5D776EFD               │
│   so_name_len: uint16                   │
│   so_bin_type: uint16                   │  ← SpaceRegistry/OpMasterDevice/Autofuse/CustomOp
│   vendor_name_len: uint32               │
│   bin_len:     uint32                   │
├─────────────────────────────────────────┤
│ so_name (so_name_len bytes)             │
├─────────────────────────────────────────┤
│ vendor_name (vendor_name_len bytes)     │
├─────────────────────────────────────────┤
│ so binary data (bin_len bytes)          │
├─────────────────────────────────────────┤
│ SoStoreItemHead (16 bytes)              │  ← 第 2 个 SO 的头
│ ...                                     │
└─────────────────────────────────────────┘
```

格式说明：

- **Magic number 校验**：每个 item 包含 magic number（`0x5D776EFD`），加载时用于校验数据完整性
- **变长字符串**：so_name 和 vendor_name 使用长度前缀的变长编码，避免固定长度字段的空间浪费
- **类型标记**：每个 item 独立记录 `so_bin_type`，加载时按类型分流到不同的缓存

### 3.5 环境信息记录

**文件路径**: `base/common/helper/model_helper.cc`

打包 SO 的同时，系统会记录编译环境信息到 `SoInOmInfo` 结构体，包含编译主机 CPU 架构、操作系统、OPP 算子包版本和编译器版本。这些信息在运行时加载时用于兼容性校验，确保 OM 文件中的 SO 与当前运行环境兼容。

## 4. 运行时：SO 加载与执行

### 4.1 加载入口

**文件路径**: `base/common/helper/model_custom_kernels_helper.cc`

模型加载时，`ModelHelper` 按以下顺序处理 SO_BINS 分区。注意：`LoadModel()`（model_helper.cc）不处理 SO_BINS，SO 加载入口在 `LoadRootModel()`（model_helper.cc）流程中：

```
ModelHelper::LoadRootModel()                         (model_helper.cc)
  └── GenerateGeRootModel()                           (model_helper.cc)
        └── LoadCustomOpRegistry()                    (model_custom_kernels_helper.cc)
              └── LoadOpSoBin()                       (model_custom_kernels_helper.cc)
                    └── GeRootModel::LoadSoBinData()  (ge_root_model.cc)
                          └── OpSoStore::Load(data, len)  ← 反序列化 SO_BINS 分区
                                └── 解析 SoStoreHead 和每个 SoStoreItemHead
                                └── 创建 OpSoBin 对象并加入 kernels_ 列表
```

### 4.2 按类型分流加载

**文件路径**: `base/common/helper/model_custom_kernels_helper.cc`、`runtime/v1/graph/load/model_manager/model_manager.cc`

`LoadOpSoBin()` 加载完成后，SO 按类型分流到不同的处理路径：

#### 4.2.1 SpaceRegistry SO 加载

SpaceRegistry SO 被注册到 `OpImplSpaceRegistryV2Array` 中，这是 RT2（Runtime V2）执行器管理动态 shape 算子实现的核心数据结构。执行器在推理时通过 registry 查找并加载对应的 tiling/infer shape 函数。

#### 4.2.2 OpMasterDevice SO 加载

**文件路径**: `runtime/v1/graph/load/model_manager/model_manager.cc`

OpMasterDevice SO 的加载（`InitOpMasterDeviceSo`，model_manager.cc）采用两套去重策略，分别存储在不同的 map 中：

- **内置 SO**：存入 `built_in_op_master_so_names_to_bin_`（model_manager.cc），通过 so 名称去重（类型+版本号保证唯一），相同名称的 SO 只保留一份
- **自定义 SO**：存入 `cust_op_master_so_names_to_bin_`（model_manager.cc），通过二进制内容去重——以完整 SO 数据为 key 在 `cust_op_master_so_datas_to_name_`（model_manager.cc）中建立映射。当多个模型引用内容相同但文件名不同的自定义算子时，系统能识别并复用已有 SO，避免重复加载

#### 4.2.3 Autofuse SO 加载

**文件路径**: `base/common/helper/model_custom_kernels_helper.cc`

`LoadOpSoBin()` 遍历所有 OpSoBin 时，对 kAutofuse 类型的 SO 并非简单缓存，而是按内容分别处理（model_custom_kernels_helper.cc）：

- **`guard_check.so`**：将其二进制内容还原为根图的 `_guard_check_so_data` 字符串属性，供运行时 guard check 逻辑使用
- **其他 Autofuse SO**：以 `vendor_name/so_name` 为 key 存入 `bin_file_buffer` 映射，并设置为根图的 ext 属性，供运行时按需加载

#### 4.2.4 CUSTOM_OPS 分区加载

**文件路径**: `base/common/helper/model_custom_kernels_helper.cc`

离线 OM 中的 `CUSTOM_OPS` 分区承载自定义算子实例序列化数据。离线加载 root model 时，即使 OM 未携带自定义算子 SO 或非空 `CUSTOM_OPS` 分区，也会创建模型级空 `CustomOpRegistry` 并注入 `GeRootModel`，用于标识该模型的自定义算子查找域。加载非空 `CUSTOM_OPS` 分区时必须写入当前模型持有的 `CustomOpRegistry`，禁止回退到进程级全局 `CustomOpFactory`，避免多模型私有自定义算子状态互相污染。RT2 `ModelConverter::ConvertGeModelToExecuteGraph()` 只消费 `GeRootModel` 已注入的 registry；若 registry 为空则视为上游构造异常，不在 Convert 阶段回退全局 registry。

#### 4.2.5 兼容性校验

**文件路径**: `base/common/helper/model_helper.cc`

加载时会校验 OM 文件中记录的 OPP 版本和编译器版本是否与当前运行环境兼容，尽早发现不兼容问题。

### 4.3 执行时调用

SO 加载到内存后，在模型执行时通过以下路径被调用：

```
模型执行请求
  └── StreamExecutor::Execute()
        └── HybridModelExecutor::Execute()
              └── NodeExecutor::Execute()
                    └── OpImplSpaceRegistry::GetFunction()  ← 查找已加载的 SO 函数
                          └── dlsym() 获取函数指针
                                └── 调用 tiling/infer shape 函数
```

对于 Single Op 场景（`runtime/v1/single_op/`），执行流程为 `SingleOpModel::BuildOp()` → `BuildTaskList()` → `BuildTEKernelAndTask()`，使用已加载的 SO 中的 kernel 实现。

## 5. Single Op 场景

### 5.1 Single Op 编译流程

**文件路径**: `api/acl/acl_op_compiler/single_op/compile/local_compiler.cpp`

Single Op（单算子）编译是 SO in OM 特性的一个重要应用场景。用户通过 ACL API 编译单个算子为 OM 文件：

```
aclopCompileOp()
  └── OpCompiler::CompileOp()
        └── LocalCompiler::DoCompile()
              └── OnlineCompileAndDump()
                    └── GeGenerator::BuildSingleOpModel()
                          └── BuildSingleOp()
                                └── 编译算子 → 生成 OM → 打包 SO
```

### 5.2 Single Op 执行

**文件路径**: `runtime/v1/single_op/single_op_model.cc`

Single Op OM 文件加载后，通过 `SingleOpModel` 类解析和执行，依次完成输入输出 tensor 描述解析、设备内存分配、地址映射设置、TaskDef 列表解析和执行任务链构建。

`SingleOpModelParam` 结构体中包含 `space_registries_` 字段，用于传递 SpaceRegistry SO 的注册信息，确保 Single Op 执行时也能访问到动态 shape 所需的 tiling 函数。

## 6. 数据结构

### 6.1 SoInOmFlag 位标志

**文件路径**: `base/common/op_so_store/op_so_store_utils.h`

位标志通过位移操作实现类型判断和设置，高位到低位依次排列：SpaceRegistry(15)、OpMasterDevice(14)、Autofuse(13)、CustomOp(12)。

**位标志值**：
- `kSpaceRegistry` (0): `0x8000`
- `kOpMasterDevice` (1): `0x4000`
- `kAutofuse` (2): `0x2000`
- `kCustomOp` (3): `0x1000`

组合示例：`0xC000` = SpaceRegistry + OpMasterDevice

### 6.2 OpSoBin 对象

**文件路径**: `inc/graph_metadef/graph/op_so_bin.h`

`OpSoBin` 封装单个 SO 文件的元数据和二进制内容，包含 SO 文件名、供应商名（built-in / vendors/xxx）、二进制数据、数据大小和 SO 类型。

### 6.3 SoStoreHead 和 SoStoreItemHead

**文件路径**: `base/common/op_so_store/op_so_store.h`

`SoStoreHead` 记录 SO 文件总数。`SoStoreItemHead` 包含 magic number（0x5D776EFD）、SO 名称长度、SO 类型枚举值、供应商名称长度和二进制数据长度。

## 7. 关键文件索引

| 文件路径 | 职责 |
|---------|------|
| `inc/graph_metadef/graph/op_so_bin.h` | `OpSoBin`、`SoBinType`、`SoInOmInfo` 定义 |
| `base/common/op_so_store/op_so_store.h` | `OpSoStore` 类定义，SO 序列化容器 |
| `base/common/op_so_store/op_so_store.cc` | `OpSoStore::Build/Load` 实现 |
| `base/common/op_so_store/op_so_store_utils.h` | `OpSoStoreUtils` 位标志操作工具 |
| `base/common/model/ge_root_model.cc` | `CheckAndSetNeedSoInOM` 检测逻辑 |
| `base/common/helper/model_helper.cc` | SO 打包和加载的核心流程 |
| `base/common/helper/model_custom_kernels_helper.cc` | `LoadOpSoBin`、`LoadCustomOpRegistry`、`SaveCustomOpsPartition` 实现 |
| `compiler/api/generator/ge_generator.cc` | `BuildSingleOpModel` 编译入口 |
| `runtime/v1/graph/load/model_manager/model_manager.cc` | `InitOpMasterDeviceSo` 运行时加载 |
| `runtime/v1/single_op/single_op_model.cc` | Single Op 模型解析和执行 |
| `api/acl/acl_op_compiler/single_op/compile/local_compiler.cpp` | ACL Single Op 编译实现 |
| `tests/ge/st/testcase/fast_runtime_v2/so_in_om_system_test.cc` | SO in OM 系统测试用例 |
