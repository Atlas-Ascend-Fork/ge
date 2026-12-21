# GE-PY Python模块类关系文档

## 概述

GE-PY是GraphEngine的Python接口模块，提供了Pythonic的图相关接口。为用户提供了便捷的图构建和操作、编译执行、Pass扩展和自定义算子扩展等功能。该模块对外头文件位于`api/python/ge/ge/`目录下。

## 目录结构

### graph模块
```

├── __init__.py      # 模块初始化文件
├── graph.py         # Graph 类定义
├── node.py          # Node 类定义
├── types.py         # 数据类型定义
├── tensor.py        # Tensor 类定义
├── tensor_desc.py   # Shape / TensorDesc 类定义
├── _attr.py         # 内部属性值类定义
└── _numeric.py      # 内部数值转换类定义
```
注：下划线开头的为Python风格下的对内模块

#### graph核心类关系图

```mermaid
graph TB
    subgraph "Python API Layer"
        Graph[Graph<br/>图类]
        Node[Node<br/>节点类]
        Tensor[Tensor<br/>张量类]
        Shape[Shape<br/>形状类]
        TensorDesc[TensorDesc<br/>张量元信息类]
        DataType[DataType<br/>数据类型枚举]
        Format[Format<br/>格式枚举]
        Placement[Placement<br/>数据存储位置枚举]
        AttrValue[_AttrValue<br/>属性值类]
    end

    subgraph "C API Wrapper Layer"
        GraphLib[graph<br/>C库包装器]
        ESBLib[esb_lib<br/>基础库包装器]
        PyGraphWrapper[pygraph_wrapper<br/>Python C API包装]
        PyESWrapper[pyes_graph_builder_wrapper<br/>Python C API包装]
    end

    subgraph "C++ Backend"
        CGraph[ge::Graph<br/>C++图对象]
        CGNode[ge::GNode<br/>C++节点对象]
        CAttrValue[ge::AttrValue<br/>C++属性值对象]
        CTensor[ge::EsCTensor<br/>C++Tenor对象]
        CTensorDesc[ge::TensorDesc<br/>C++张量元信息对象]
    end

    %% Python层关系
    Graph -->|"包含多个"| Node
    Graph -->|"使用"| DataType
    Graph -->|"使用"| Format
    Graph -->|"使用"| AttrValue
    Tensor -->|"包含"| DataType
    Tensor -->|"包含"| Format
    Tensor -->|"包含"| Placement
    Tensor -->|"获取"| TensorDesc
    TensorDesc -->|"包含"| Shape
    TensorDesc -->|"包含"| DataType
    TensorDesc -->|"包含"| Format
    Node -->|"使用"| AttrValue
    Node -->|"获取/更新输入输出描述"| TensorDesc

    %% Python到C API
    Graph -.->|"通过"| GraphLib
    Node -.->|"通过"| GraphLib
    AttrValue -.->|"通过"| GraphLib
    Tensor -.->|"通过"| GraphLib
    Tensor -.->|"通过"| ESBLib
    GraphLib -->|"调用"| PyGraphWrapper
    ESBLib -->|"调用"| PyESWrapper

    %% C API到C++
    PyGraphWrapper -->|"转换为"| CGraph
    PyGraphWrapper -->|"转换为"| CGNode
    PyGraphWrapper -->|"转换为"| CAttrValue
    PyGraphWrapper -->|"转换为"| CTensor
    PyGraphWrapper -->|"转换为"| CTensorDesc
    PyESWrapper -->|"转换为"| CTensor
```

#### 类详细说明

##### 1. Graph类

**文件位置**: `graph.py`

**功能**: 图操作的主要接口类

**主要方法**:
- `__init__(name)` - 初始化图
- `get_all_nodes()` - 获取所有节点
- `get_direct_node()` - 获取直接连接节点
- `find_node_by_name(name)` - 根据名称获取节点
- `get_attr(key)` - 获取图属性
- `set_attr(key, value)` - 设置图属性
- `remove_node(node)` - 移除节点
- `remove_edge(src_node, src_port_index, dst_node, dst_port_index)` - 移除边
- `add_data_edge(src_node, src_port_index, dst_node, dst_port_index)` - 添加数据边
- `add_control_edge(src_node, dst_node)` - 添加控制边
- `save_to_air(file_path)` - 将图保存成AIR文件
- `load_from_air(file_path)` - 从AIR文件加载图
- `get_all_subgraphs()` - 获取所有子图
- `get_subgraph(name)` - 根据名称获取子图
- `add_subgraph(subgraph)` - 添加子图，以子图的名称为key，不允许出现重复。若添加名称相同的子图，添加子图失败
- `remove_subgraph(name)` - 根据名称移除子图

**属性**:
- `_handle` - 底层C图对象的句柄
- `_owns_handle` - 是否拥有句柄的所有权
- `_owner` - 句柄所有者
- `_name` - 图名称

**关系**:
- 通过`graph_lib`调用底层C API
- 管理多个`Node`对象

##### 2. Node类

**文件位置**: `node.py`

**功能**: 图节点操作接口类

**主要方法**:
- `get_attr(key)` - 获取节点属性（可返回string / number / list / `Tensor`等Python值）
- `set_attr(key, value)` - 设置节点属性
- `set_subgraph(subgraph_ir_name, subgraph)` - 将一张图绑定到指定的子图槽位并登记到根图
- `set_subgraphs(subgraph_ir_name, subgraphs)` - 按列表顺序为一组槽位绑定子图并登记到根图，绑定数量由列表长度决定
- `get_in_data_nodes_and_port_indexes(in_index)` - 获取输入节点和端口
- `get_out_data_nodes_and_port_indexes(out_index)` - 获取输出节点和端口
- `get_inputs_size()` - 获取输入数量
- `get_outputs_size()` - 获取输出数量
- `has_attr(key)` - 是否含有节点属性
- `get_input_desc(index)` - 获取第`index`个输入的`TensorDesc`
- `update_input_desc(index, tensor_desc)` - 更新第`index`个输入的`TensorDesc`
- `get_output_desc(index)` - 获取第`index`个输出的`TensorDesc`
- `update_output_desc(index, tensor_desc)` - 更新第`index`个输出的`TensorDesc`

**属性**：

- `_handle` - 底层C节点对象的句柄
- `_owns_handle` - 是否拥有句柄的所有权
- `name` - 节点名称（只读属性）
- `type` - 节点类型（只读属性）

**关系**:
- 通过`graph_lib`调用底层C API
- 与`Graph`对象关联

##### 3. DataType枚举

**文件位置**: `types.py`

**功能**: 定义支持的数据类型

**关系**:
- 与C++ 中的`ge::DataType`对应
- 在`Graph`和`Node`操作中使用

##### 4. Format枚举

**文件位置**: `types.py`

**功能**: 定义张量格式

**关系**:
- 与C++ 中的`ge::Format`对应
- 用于张量形状和格式描述

##### 5. Placement枚举

**文件位置**: `types.py`

**功能**: 定义Tensor数据的存储位置

**关系**:
- 与C++ 中的`ge::Placement`对应
- 用于描述数据存放的存储位置

#### 依赖关系

- **内部依赖**:
  - Graph库
  - `ge._capi.pygraph_wrapper` - C API包装器

- **外部依赖**:
  - ctypes库

##### 6. Tensor类

**文件位置**: `tensor.py`

**功能**: 张量数据类

`Tensor` 构造数据的存储宽度遵循声明的 `DataType`：Python bool 值仅在 `DT_BOOL` 下使用 `c_bool`，在其他支持的数据类型下沿已有数值转换路径打包，保证缓冲区类型与传入 C API 的 dtype 一致。

**主要方法**:
- `set_format(format)` - 设置格式
- `get_format()` - 获取格式
- `set_data_type(data_type)` - 设置数据类型
- `get_data_type()` - 获取数据类型
- `get_tensor_desc()` - 获取张量元信息描述
- `get_shape()` - 获取形状
- `get_data()` - 获取数据
- `get_placement()` - 获取数据所在存储位置
- `to_device()` - 将当前Tensor从Host移动到Device
- `to_host()` - 将当前Tensor从Device移动到Host

**属性**：
- `_handle` - 底层C节点对象的句柄
- `_owns_handle` - 是否拥有句柄的所有权
- `_owner` - 句柄所有者
**关系**:
- 通过`graph_lib`和`esb_lib`调用底层C API
- 与`Session`对象关联

##### 7. TensorDesc类

**文件位置**: `tensor_desc.py`

**功能**: 张量元信息描述类，用于描述shape、format、data type以及origin shape/origin format。

**主要方法**:
- `__init__(shape=None, format=Format.FORMAT_ND, data_type=DataType.DT_FLOAT)` - 创建TensorDesc；`shape=None`表示标量
- `get_shape()` / `set_shape(shape)` - 获取或设置shape
- `get_origin_shape()` / `set_origin_shape(shape)` - 获取或设置origin shape
- `get_format()` / `set_format(format)` - 获取或设置format
- `get_origin_format()` / `set_origin_format(format)` - 获取或设置origin format
- `get_data_type()` / `set_data_type(data_type)` - 获取或设置data type

**属性**:
- `shape` - 张量形状
- `origin_shape` - 原始张量形状
- `format` - 张量存储格式
- `origin_format` - 原始张量格式
- `data_type` - 张量数据类型

**关系**:
- 通过`graph_lib`调用底层C API
- 与`Tensor`和`Node`对象关联

##### 8. Shape类

**文件位置**: `tensor_desc.py`

**功能**: 张量形状类，继承自Python `list`，保持普通列表的比较、遍历和索引行为，同时提供形状相关辅助方法。

**主要方法**:
- `get_shape_size()` - 获取形状元素总数；空shape返回`0`，包含未知维度`-1`或`-2`时返回`-1`
- `is_unknown_shape()` - 判断是否包含未知维度

**关系**:
- 用于描述张量形状

### utils模块

#### 目录结构
```

├── utils/
│   ├── __init__.py             # 导出 GeUtils
│   └── ge_utils.py             # GeUtils 公共工具接口
```

#### 类详细说明

##### 1. GeUtils类

**文件位置**: `utils/ge_utils.py`

**功能**: GE公共工具接口，面向`Graph` / `Node`对象提供Shape推导与节点AICore支持性校验能力。

**主要方法**:
- `infer_shape(graph, input_shapes)` - 给定输入shape, 对传入的graph做全图shape推导；本接口只做shape推导，不对图做任何其他优化（如常量折叠、死边消除等）
- `check_node_support_on_aicore(node)` - 校验指定node是否支持在AICore上执行

**关系**:
- 通过`ge_utils_lib`调用底层C API

### allocator模块

#### 目录结构
```
allocator/
├── __init__.py           # 模块初始化文件
└── allocator.py          # Allocator、MemBlock 定义
```

#### 类详细说明

##### 1. MemBlock类

**文件位置**: `allocator.py`

**功能**: 描述由allocator管理的一段Device内存。

**主要属性**:
- `addr` - Device侧地址
- `size` - 内存大小（字节）

##### 2. Allocator类

**文件位置**: `allocator.py`

**功能**: 内存分配器抽象基类

**主要方法**:
- `malloc(size)` - 申请一段Device内存，返回`MemBlock`
- `free(block)` - 释放`malloc()`返回的`MemBlock`

**关系**:
- 由`Session.register_external_allocator()`注册到指定stream，在`Session.run_graph_with_stream_async()`时使用该allocator

### ge_global模块
#### 目录结构
```

├── __init__.py           # 模块初始化文件
└── geapi.py              # GeApi接口文件
```
#### 类详细说明
##### 1. Geapi类
**文件位置**: `geapi.py`

**功能**：提供GE初始化和析构

**主要方法**:

- `ge_initialize(config)` - GE初始化，成功时返回整数状态码 `0`
- `ge_finalize()` - GE析构，成功时返回整数状态码 `0`

  **关系**:
- 通过`geapi_lib`调用底层C API

**使用示例**:
```python
from ge.ge_global import GeApi

ge_api = GeApi()
# 调用GE初始化函数
config = {"ge.exec.deviceId":"2", "ge.graphRunMode":"0"}
ge_api.ge_initialize(config)
# 调用GE资源释放函数
ge_api.ge_finalize()
```

### offline_compile模块
#### 目录结构
```

├── __init__.py           # 模块初始化文件
└── offline_compile.py    # 离线图编译接口文件
```
#### 接口说明
##### 1. offline_compile模块
**文件位置**: `offline_compile.py`

**功能**：离线图编译接口

**主要接口**:
- `build_initialize(global_options)` - 模型构建初始化，用于申请资源
- `build_finalize()` - 系统完成模型构建后，通过该接口释放资源
- `build_model(graph, build_options)` - 将输入的Graph编译为适配AI处理器的离线模型，并保存到内存缓冲区
- `save_model(output_file, model)` - 将离线模型序列化并保存到指定文件中
- `bundle_build_model(graph_with_options)` - 将输入的一组Graph编译为适配AI处理器的离线模型，并保存到内存缓冲区，该接口适用于权重更新场景
- `bundle_save_model(output_file, model)` - 将离线模型序列化并保存到指定文件中，该接口适用于权重更新场景

**辅助类型**:
- `ModelBuffer` - 内存缓冲区中的序列化模型数据，持有底层C模型对象的句柄
- `GraphWithOptions` - bundle编译时的图和编译选项对

**关系**:
- 通过`offline_compile_lib`调用底层C API
- 输入依赖`Graph`对象

**使用示例**:
```python
from ge.offline_compile import build_initialize, build_finalize, build_model, save_model
from ge.graph import Graph

# 创建Graph
graph = Graph("test_graph")
# 初始化模型构建
build_initialize({"ge.socVersion": "Ascend910B1"})
# 编译模型
model = build_model(graph, {"input_format": "ND"})
# 保存模型
save_model("sample", model)
# 释放模型构建资源
build_finalize()
```

### Session模块

#### 目录结构
```

├── __init__.py           # 模块初始化文件
└── session.py            # session接口文件
```
#### 类详细说明
##### 1. Session类

**文件位置**: `session.py`

**功能**: 图编译执行操作接口类

**主要方法**:
- `__init__()` - 初始化session
- `add_graph(graph_id, add_graph, options)` - 添加图
- `remove_graph(graph_id)` - 移除图
- `run_graph(graph_id, inputs)` - 运行图
- `register_external_allocator(stream, allocator)` - 为指定stream注册外置allocator
- `unregister_external_allocator(stream)` - 注销指定stream的外置allocator
- `run_graph_with_stream_async(graph_id, stream, inputs)` - 在指定stream上异步执行图

**属性**：
- `_handle` - 底层C节点对象的句柄
- `_owns_handle` - 是否拥有句柄的所有权

  **关系**:
- 通过`session_lib`调用底层C API
  **使用示例**:
```python
from ge.session import Session
from ge.ge_global import GeApi
from ge.graph import Graph
from ge.graph import Tensor
from ge.graph.types import DataType, Format

# 调用GE初始化函数
config = {"ge.exec.deviceId":"2", "ge.graphRunMode":"0"}
GeApi.ge_initialize(config)
# 创建session
session = Session()
# 创建Graph
graph = Graph("test_graph")
# 设置Graph_id
graph_id = 0
# 添加Graph
session.add_graph(graph_id,graph)
# 创建input_tensor_list
tensor = Tensor([1, 2, 3, 4, 5, 6], data_type=DataType.DT_INT8, format=Format.FORMAT_ND, shape=[1, 2, 3])
input_tensor_list = []
input_tensor_list.append(tensor)
# 运行graph
output_tensor_list = session.run_graph(graph_id,input_tensor_list)
# 调用GE资源释放函数
GeApi.ge_finalize()
```


### passes模块

#### 目录结构
```

├── __init__.py      # 模块初始化，导出公共 API
├── base.py          # Pass 基类定义（FusionBasePass、PatternFusionPass、DecomposePass 等）
├── pattern.py       # Pattern / NodeIo 等模式匹配辅助接口
├── replacement.py   # replacement graph 构建辅助接口
├── registry.py      # Pass 注册中心与装饰器
├── bootstrap.py     # 插件发现与加载
├── fallback_runtime.py # 组件 fallback 入口(无匹配预编译 artifact 时现场编译 so)
└── _bridge.py       # Bridge 运行时辅助（Pass 实例管理，供 C++ bridge .so 回调）
```
注：下划线开头的为Python风格下的对内模块

注：`PassContext`、`MatchResult`、`Pattern`、`PatternMatcherConfig`等对象由`_ge_pass_native.so`提供native-backed实现，`base.py` / `pattern.py`负责对外导出与少量Python辅助封装。

#### 运行时native artifact选择

`_ge_pass_native.so`与`libge_python_pass_bridge.so`作为同一套artifact set成套发布，目录固定为：

```text
ge/passes/python_pass_artifacts/<python_tag>-<platform>/manifest.json
ge/passes/python_pass_artifacts/<python_tag>-<platform>/_ge_pass_native.so
ge/passes/python_pass_artifacts/<python_tag>-<platform>/libge_python_pass_bridge.so
```

主wheel保持一份纯Python接口，不再内置当前Python的默认native artifact set。native子wheel按`cp37`到`cp314`的Python minor版本矩阵分别承载预制artifact set。native子wheel通过标准`bdist_wheel`生成。仓内提供矩阵builder入口用于自动嗅探PATH中可用的Python minor版本并分别构建；如果某个Python可执行文件存在但开发头文件或libpython不完整，builder会跳过该版本并继续构建其他可用版本。
run包可携带多个`ge_py_pass_bridge` native子wheel，但安装脚本只应安装与当前执行安装脚本的Python解释器兼容的一个子wheel；推荐使用`pip install --no-index --find-links <ge-compiler/lib64> <ge_py wheel> ge-py-pass-bridge`，由pip按wheel tag自动选择。运行时选择顺序为：

1. 与当前进程Python tag、平台tag、bridge ABI匹配的预制artifact。
2. runtime fallback codegen新生成到`ge/passes/python_pass_artifacts/<python_tag>-<platform>/`，且与当前进程Python tag、平台tag、bridge ABI匹配的artifact。

#### 类详细说明

##### 1. PassStage枚举

**文件位置**: `base.py`

**功能**: 定义Pass执行阶段

**枚举值**:
- `BEFORE_INFER_SHAPE` - 在InferShape之前执行
- `AFTER_INFER_SHAPE` - 在InferShape之后执行
- `AFTER_BUILTIN_FUSION_PASS` - 在内置融合Pass之后执行
- `AFTER_ORIGIN_GRAPH_OPTIMIZE` - 在原始图优化之后执行

##### 2. PassContext native-backed wrapper

**文件位置**: `base.py`

**功能**: Python侧的Pass上下文视图

**主要方法**:
- `get_pass_name()` - 获取Pass名称
- `set_pass_name(pass_name)` - 设置Pass名称
- `get_option_value(option_key)` - 获取编译选项
- `get_error_message()` - 获取错误信息
- `set_error_message(error_message)` - 设置错误信息

##### 3. MatchResult native-backed wrapper

**文件位置**: `base.py`

**功能**: 模式匹配结果

**主要方法**:
- `get_matched_nodes()` - 获取当前匹配命中的节点列表
- `get_captured_tensor(capture_index)` - 获取指定capture的`NodeIo`
- `get_pattern_graph_name()` - 获取pattern graph名称
- `__str__()` - 返回可读字符串表示

##### 4. SubgraphRewriter native-backed wrappers

**文件位置**: `graph_rewriter_binding.cc`

**功能**: Python侧的子图边界描述与子图替换接口，用于支持graph base类pass的“子图替换”能力。

**主要类/方法**:
- `SubgraphInput` - 描述一个subgraph输入（一个输入可对应多个边界上的node input）
  - `SubgraphInput() / SubgraphInput([(node, out_index), ...])` - 构造subgraph输入
  - `add_input(node, out_index)` - 追加一个输入锚点（`node`为`ge.graph.Node`，`out_index`为其输出index）
- `SubgraphOutput` - 描述一个subgraph输出
  - `SubgraphOutput() / SubgraphOutput(node, out_index)` - 构造subgraph输出
  - `set_output(node, out_index)` - 设置输出锚点
- `SubgraphBoundary` - 描述待替换子图的输入/输出边界
  - `add_input(index, input)` - 绑定第`index`个boundary input到`SubgraphInput`
  - `add_output(index, output)` - 绑定第`index`个boundary output到`SubgraphOutput`
- `SubgraphRewriter.replace(boundary, replacement)` - 执行子图替换
  - `boundary`：`SubgraphBoundary`
  - `replacement`：`ge.graph.Graph`（replacement图会在C++ 侧拷贝并完成重连）
- `SubgraphRewriter.replace(boundary, replacement, context=context)` - 自动执行可融合检查、子图替换和融合结果上报；成功返回`None`，失败抛出`RuntimeError`

##### 5. Pattern / NodeIo / PatternMatcherConfig

**文件位置**: `pattern.py`、`base.py`

**功能**:
- `Pattern` - native-backed pattern wrapper，负责持有pattern graph与capture信息
- `NodeIo` - Python侧描述节点输出位置的轻量helper
- `PatternMatcherConfig` / `PatternMatcherConfigBuilder` - 模式匹配配置对象与builder

**主要接口**:
- `Pattern(graph)` - 从`ge.graph.Graph`构造pattern
- `Pattern.capture_tensor(source, index=0)` - 记录capture tensor
- `Pattern.get_captured_tensors()` - 获取capture列表
- `create_pattern(graph)` - 显式构造`Pattern`
- `PatternMatcherConfigBuilder.enable_const_value_match()` - 打开常量值匹配
- `PatternMatcherConfigBuilder.enable_ir_attr_match()` - 打开IR属性匹配
- `PatternMatcherConfigBuilder.build()` - 生成配置对象

##### GraphFuseInspector native helper

**文件位置**: `graph_fuse_inspector_binding.cc`、`fuse_inspector.py`

**功能**: 为graph base类pass提供改图前的融合可行性检查和改图后的融合结果上报。

**主要接口**:
- `can_fuse(nodes: Iterable[Node]) -> FuseCheckResult` - 检查节点集合融合成单节点后是否满足stream label和无环约束
- `report_fuse(nodes_before, nodes_after, context) -> None` - 在自定义改图完成后、旧节点删除前上报融合结果
- `FuseCheckResult.ok` - 是否可融合
- `FuseCheckResult.reason` - 不可融合原因；可融合时为空字符串

native binding将Python `Node` iterable转换为`std::vector<GNode>`，调用`GraphFuseInspectorUtils::CanFuse`，再由`fuse_inspector.py`将native返回的`(bool, str)`包装为不可变dataclass。业务不可融合返回`FuseCheckResult(False, reason)`；输入类型错误或Node handle失效时抛出Python异常。`report_fuse`无需适配返回值，由`fuse_inspector.py`直接重导出native实现；失败时设置context错误信息并抛出`RuntimeError`，其中空`nodes_after`表示只删除旧节点。

##### InferShape native helper

**文件位置**：`base.py`、`native_bindings/infer_shape_binding.cc`

**功能**：用于为Python Fusion Pass推导replacement graph的Shape、DataType和Format。

**主要接口**：
- `infer_shape(replacement, source) -> None`：`source`可传入`MatchResult`、`Node`和`SubgraphBoundary`

native binding根据`source`类型调用`InferShapeUtil`的对应重载，先将source的边界输入描述同步到replacement graph的Data节点，再执行全图推导，原地更新图中算子的输出描述。本接口不读取或校验当前PassStage，在任意阶段调用时都会立即执行推导。`MatchResult`仅在当前Pass回调期间有效。推导失败时抛出`RuntimeError`，异常信息中包含replacement graph名称、source类型，以及可获取时的source名称。

##### 6. FusionBasePass类

**文件位置**: `base.py`

**功能**: 基础融合Pass基类，直接操作图结构

**主要方法**:
- `run(graph, context)` - 执行Pass，接收图对象和`PassContext`，返回`None` / `bool` / `int`状态值

**关系**:
- `PatternFusionPass`和`DecomposePass`的父类
- 通过`register_fusion_pass`装饰器注册到全局Pass注册中心

##### 7. PatternFusionPass类

**文件位置**: `base.py`

**功能**: 基于模式匹配的融合Pass基类

**主要方法**:
- `patterns()` - 定义匹配模式，返回模式列表
- `meet_requirements(match_result)` - 判断匹配结果是否满足融合条件，默认返回True
- `replacement(match_result)` - 根据匹配结果生成替换子图，必须返回`Graph`

**可选构造参数**:
- `matcher_config` - `PatternMatcherConfig`，用于控制常量值匹配、IR属性匹配等matcher选项

**设计约束**:
- **不支持用户自定义`run()`方法**：`PatternFusionPass`复用C++ 的`Run()`实现来执行标准的pattern-match-replacement流程。Python侧只需实现`patterns()`、`meet_requirements()`和`replacement()`三个hook即可。
- **若子类覆写`run()`会在类定义阶段直接抛出`TypeError`**：避免用户误以为`run()`会在`PatternFusionPass`路径中被调用。
- **不支持在`replacement()`中返回`None`表示跳过**：若希望放弃当前匹配，需在`meet_requirements()`中返回`False`。
- **需要完全自定义`run()`逻辑的场景**：请直接使用`FusionBasePass`基类。

**关系**:
- 继承自`FusionBasePass`
- 通过`register_fusion_pass`装饰器注册

##### 8. DecomposePass类

**文件位置**: `base.py`

**功能**: 算子分解Pass基类

**类属性**:
- `op_types` - 需要分解的算子类型列表

**主要方法**:
- `meet_requirements(node)` - 判断节点是否满足分解条件，默认返回True
- `replacement(node)` - 将节点分解为多个子节点，必须返回`Graph`

**设计约束**:
- **不支持用户自定义`run()`方法**：`DecomposePass`复用C++ 的`Run()`实现来执行标准的node-filter-replacement流程。Python侧只需实现`meet_requirements()`和`replacement()`两个hook即可。
- **若子类覆写`run()`会在类定义阶段直接抛出`TypeError`**：避免用户误以为`run()`会在`DecomposePass`路径中被调用。
- **不支持在`replacement()`中返回`None`表示跳过**：若希望放弃当前节点，需在`meet_requirements()`中返回`False`。
- **`op_types`由`register_decompose_pass(..., op_types=[...])`声明并固化到descriptor**：Python基类不再自行维护另一套构造参数。

**关系**:
- 继承自`FusionBasePass`
- 通过`register_decompose_pass`装饰器注册

##### 9. PassDescriptor数据类

**文件位置**: `registry.py`

**功能**: 规范化的Python Pass描述符

**属性**:
- `descriptor_key` - 描述符唯一键（格式：`模块名:类名:Pass名`）
- `pass_name` - Pass名称
- `module_name` - 所属模块名
- `class_name` - 类名
- `stage` - 执行阶段（PassStage）
- `kind` - Pass类型（`fusion_base`、`pattern_fusion`、`decompose`）
- `cls` - Pass类引用
- `op_types` - 关联的算子类型列表

#### 注册与发现

**装饰器**:
- `register_fusion_pass(name, stage, kind=None)` - 注册FusionBasePass或PatternFusionPass
- `register_decompose_pass(name, stage, op_types)` - 注册DecomposePass

**发现机制**:
- 通过环境变量`ASCEND_GE_PY_PASS_PATH`指定Pass文件或目录路径
- `bootstrap.py`负责扫描路径并动态加载Python模块
- 支持单个`.py`文件和包含`__init__.py`的Python包
- 加载单文件插件时临时将其父目录加入`sys.path`，供插件显式导入同目录依赖；成功或失败后均恢复路径。
- 单文件插件加载期间导入的模块按Python标准规则写入`sys.modules`并随进程保留，因此不同单文件插件目录下的同名依赖不保证隔离，后加载的插件会复用已缓存的模块。

**使用示例**:
```python
from ge.passes import (
    FusionBasePass, PatternFusionPass, DecomposePass,
    PassStage, PassContext,
    register_fusion_pass, register_decompose_pass
)

# 1. FusionBasePass 示例
@register_fusion_pass(name="MyFusionPass", stage=PassStage.AFTER_INFER_SHAPE)
class MyFusionPass(FusionBasePass):
    def run(self, graph, context: PassContext):
        # 实现图融合逻辑
        return graph

# 2. PatternFusionPass 示例
@register_fusion_pass(name="MyPatternPass", stage=PassStage.BEFORE_INFER_SHAPE)
class MyPatternPass(PatternFusionPass):
    def patterns(self):
        return [...]

    def meet_requirements(self, match_result):
        return True

    def replacement(self, match_result):
        pass

# 3. DecomposePass 示例
@register_decompose_pass(
    name="MyDecomposePass",
    stage=PassStage.BEFORE_INFER_SHAPE,
    op_types=["MyOp"]
)
class MyDecomposePass(DecomposePass):
    def replacement(self, node):
        pass
```

加载自定义Pass：
```bash
export ASCEND_GE_PY_PASS_PATH=/path/to/my_pass.py:/path/to/pass_dir/
```

更多设计细节请参考[Python Pass 设计文档](ge_python_pass_design.md)。

### custom_op模块

#### 目录结构
```
custom_op/
├── __init__.py              # 模块初始化，导出公共 API
├── proto.py                 # Python 自定义算子原型解析、描述符和注册中心
├── registry.py              # Python 自定义算子实现注册中心与装饰器
├── bootstrap.py             # 插件发现与加载
├── context.py               # schema-bound execute/compile 的当前执行上下文绑定
├── _bridge.py               # Bridge 运行时辅助（实例管理，供 C++ bridge .so 回调；含 scope 会话 API）
├── _portable.py             # Portable 方法契约校验
├── _deployment.py           # Python 源码定位、分组冻结、SHA-256/artifact_id、descriptor 快照（保存侧，Python 源码打包进 OM）
├── _scope.py                # 模型级 scope 的 Python 侧实现（加载侧）：scope 开关、scope-local impl capture、内存 source 初始化、descriptor 收集
├── _native.py               # native module 装载与 re-export
├── _artifact_utils.py       # 运行时 artifact 选择辅助
├── fallback_runtime.py      # 组件 fallback 入口(无匹配预编译 artifact 时现场编译 so)
├── _ge_custom_op_native.pyi # native module 类型桩
└── native_bindings/         # _ge_custom_op_native.so 的 pybind11 绑定实现
```
注：下划线开头的为Python风格下的对内模块。

注：`EagerOpExecutionContext`、`OpCompileContext`、`CompilePlatformInfo`和`AnnotatedArgsContext`由`_ge_custom_op_native.so`提供native-backed实现；执行期、编译期或`infer_meta`回调中返回、接收的`Tensor`、`TensorDesc`、`StorageShape`、`StorageFormat`、`Shape`、`TensorPlacement`等运行时数据结构由`ge.runtime`模块提供。

#### 模块定位

Python自定义算子的长期目标是支持用户使用Python描述自定义算子原型，并实现自定义算子的各类能力。当前通过反射实现类上的可调用`execute`、`compile`、`declare_launch_args`和成对的`serialize`/`deserialize`方法，分别识别执行能力、图编译能力、静态图声明式地址刷新能力和Portable状态快照能力，不要求用户类继承任何能力基类。执行入口统一按照canonical IR输入、属性顺序绑定，执行上下文通过`get_execute_ctx()`在回调内访问；`compile`和`declare_launch_args`按canonical IR绑定输入、输出和属性。Python原型通过`register_op`注册到`OperatorFactory`后，编译期和RT2动态Shape路径会调用同一Python `infer_meta`回调：编译期回写输出shape、dtype和origin dtype，RT2运行期只回写输出shape。

#### 运行时native artifact选择

`_ge_custom_op_native.so`与`libge_python_custom_op_bridge.so`作为同一套artifact set成套发布，目录固定为：

```text
ge/custom_op/python_custom_op_artifacts/<python_tag>-<platform>/manifest.json
ge/custom_op/python_custom_op_artifacts/<python_tag>-<platform>/_ge_custom_op_native.so
ge/custom_op/python_custom_op_artifacts/<python_tag>-<platform>/libge_python_custom_op_bridge.so
```

运行时根据当前进程中已加载的 Python 解释器版本、平台 tag 和 bridge ABI 选择匹配 artifact。正式发布按 `cp39`、`cp310`、`cp311`、`cp312`、`cp313` 和 `cp314` 提供独立 native 子 wheel，主 `ge_py` wheel 只包含纯 Python 代码。`ge.runtime` 的 runtime native 由独立 runtime wheel 承载并单独按 `native_abi` 选择；custom-op wheel 只承载 custom-op bridge/native，三者 ABI 独立维护；ONNX 插件 wheel（`ge_py_onnx_plugin_bridge`）只承载 ONNX 插件 bridge/native，按 `bridge_abi` 选择，artifact 目录为 `ge/onnx_plugin/python_onnx_plugin_artifacts/`。pass、runtime、custom-op、ONNX 插件四者的加载决策（预置 artifact → fallback 逐级尝试、失败原因聚合诊断）统一由 `ge/_internal/native_loader.py` 实现，C++ pass/custom-op/ONNX 插件 bridge 的 Python 进程内/子进程 fallback 执行统一由 `base/common/python_runtime/python_fallback_codegen_helper.h` 提供；均只接受通过 manifest 校验（Python tag、平台 tag、ABI）的 artifact；未命中预编译产物时，runtime 先负责自身 fallback，custom-op、ONNX 插件再按需生成自身 artifact set。ONNX 插件的加载细节见 [ONNX 插件 Python 化设计文档](onnx_plugin_design.md)。

#### 类详细说明

##### 1. EagerOpExecutionContext native-backed wrapper

**文件位置**: `_native.py`、`_ge_custom_op_native.pyi`

**功能**: Python侧的自定义算子执行上下文视图。

**主要方法**:
- `malloc_output_tensor(index, shape, format, dtype)` - 为某个输出tensor申请device内存，并初始化输出tensor的基本信息
- `make_output_ref_input(output_index, input_index)` - 指定某输出的内存地址引用自某个输入
- `malloc_workspace(size)` - 分配workspace内存，placement为device，返回地址整数
- `get_output_tensor(index)` - 获取index指定的输出`Tensor`
- `get_stream()` - 获取所属执行流地址整数

##### 2. RuntimeAttrs native-backed wrapper

**文件位置**: `native_bindings/runtime_attrs_binding.h`

**功能**: 桥接层内部的运行时属性borrowed view，不通过`ge.custom_op`对外导出。schema-bound调用由bridge根据canonical IR属性类型选择对应的typed reader，将属性物化为Python值后传给回调。

**主要方法**:
- 标量：`get_int`、`get_float`、`get_bool`、`get_str`、`get_data_type`、`get_tensor`
- 列表：`get_list_int`、`get_list_float`、`get_list_bool`、`get_list_str`、`get_list_data_type`、`get_list_list_int`
- `get_attr_num()` - 获取运行时属性数量

##### 3. get_execute_ctx函数

**文件位置**: `context.py`

**功能**: 获取当前schema-bound `execute`回调的`EagerOpExecutionContext`。在回调外或回调结束后调用会抛出`RuntimeError`。

##### 4. AnnotatedArgsContext与声明式kernel参数

**文件位置**: `_native.py`、`_ge_custom_op_native.pyi`

`declare_launch_args`是静态图编译期callback。它通过`get_declare_launch_args_ctx()`取得当前`AnnotatedArgsContext`，再用`create_kernel_args()`和`add_launch()`声明kernel。

```python
@register_op_impl(op_type="AnnotatedAddCustom")
class AnnotatedAddCustom:
    def declare_launch_args(self, x: Tensor, y: Tensor, z: Tensor) -> None:
        ctx = get_declare_launch_args_ctx()
        args = ctx.create_kernel_args()
        args.append_input(0, x)
        args.append_input(1, y)
        args.append_output(0, z)
        ctx.add_launch(
            AnnotatedKernelLaunchInfo(
                kernel_name="add_custom",
                kernel_bin=kernel_bin,
                block_dim=8,
                stream_id=ctx.get_stream_id(),
            ),
            args,
        )
```

方法参数按IR schema绑定：inputs在前、outputs次之、attrs作为keyword-only参数。required input/output使用`Tensor`，optional input使用`Optional[Tensor]`，dynamic input/output使用`List[Tensor]`。返回注解和返回值都必须为`None`。

`append_input(instance_index, tensor)`和`append_output(instance_index, tensor)`的index是当前计算节点输入、输出的实例平铺index。对于动态输入或输出，同一IR槽位展开出的多个tensor实例分别占用连续index。`AnnotatedArgsContext`、Tensor、workspace和`AnnotatedKernelArgs`在callback结束后失效；`add_launch`会消费builder。

同一AnnotatedArgs task-plan生命周期只调用一次`declare_launch_args`，并缓存本次声明形成的task plan；后续生成阶段只根据当前`RunContext`物化缓存的task plan，不再回调Python。新的task-plan生命周期会重新调用声明方法。每次回调中的borrowed object只能在该次回调内使用，不得跨回调复用。编译期把最终选择的刷新方式保存到`_custom_task_args_mode`，模型加载时以该属性为第一事实来源；没有该属性的旧OM保留registry查询和`args_format`兼容兜底。模型执行路径不调用Python。

##### 5. Python Compile与编译上下文

**文件位置**: `context.py`、`_native.py`、`_ge_custom_op_native.pyi`

`compile`是图编译期回调，只支持schema-bound形式。GE根据Ascend IR算子原型将输入、输出作为位置参数，将属性作为keyword-only参数传入；返回注解和返回值都必须为`None`。回调通过`get_compile_ctx()`查询编译option，通过`get_compile_platform_info()`查询平台资源、核数和SoC信息。

`OpCompileContext`、`CompilePlatformInfo`、输入输出`Tensor`和属性视图都是当前回调内有效的借用对象，回调返回或抛出异常后失效。编译回调不在模型加载和执行阶段调用，Python实现、实例状态和kernel binary不写入OM。

##### 6. Portable状态接口

**文件位置**: `_portable.py`、`registry.py`、`_bridge.py`

`serialize`和`deserialize`是Portable能力的成对普通实例方法，签名为`serialize(self) -> bytes`和`deserialize(self, data: bytes) -> None`。GE不新增Python `PortableOp`基类、context或payloadwrapper。两个方法必须同时存在且均为普通实例方法，不支持`staticmethod`或`classmethod`；`self`和`data`以外不允许额外参数、默认值、keyword-only参数、`*args`或`**kwargs`；参数和返回注解必须显式存在。

```python
@register_op_impl(op_type="AddPortableCustom")
class AddPortableCustom:
    def __init__(self) -> None:
        self._state: dict[str, bytes] = {}

    def serialize(self) -> bytes:
        return encode_state(self._state)

    def deserialize(self, data: bytes) -> None:
        self._state = decode_state(data)
```

`serialize`返回非空`bytes`，长度范围为`1..UINT32_MAX`，拒绝`bytearray`、`memoryview`、空`bytes`和超长结果。`deserialize`接收拥有自身存储的Python `bytes`，必须返回`None`。payload对GE完全不透明：GE不使用pickle，不解析用户协议，不提供版本头或兼容性fallback。每个方向各发生一次Python/C++ `bytes`复制，不使用borrowed buffer。

编译侧`compile`与`serialize`复用同一holder；恢复侧创建新holder，先通过`cls()`获得空实例，再调用一次`deserialize()`，恢复后其他capability继续复用该实例。`portable`可与`eager_execute`、`compilable`、`annotated_args`等capability独立组合。Python异常和非法返回值统一转换为`GRAPH_FAILED`，不重试，不fallback。

##### 7. OpImplDescriptor 数据类

**文件位置**: `registry.py`

**功能**: 规范化的Python自定义算子实现描述符。

**属性**:

- `descriptor_key` - 描述符唯一键（格式：`模块名:类名:算子类型`）
- `op_type` - 自定义算子类型
- `module_name` - 所属模块名
- `class_name` - 类名
- `interfaces` - 能力接口列表，可包含`"eager_execute"`、`"compilable"`、`"annotated_args"`和`"portable"`或其合法组合
- `cls` - Python 实现类引用

#### 注册与发现

**装饰器**:
- `register_op(op_type, mutates_args=(), output_names=None)` - 根据被装饰函数的类型标注声明并收集 Python 自定义算子原型；被装饰函数同时作为 `infer_meta` 回调，返回输出 `TensorDesc`
- `register_op_impl(op_type)` - 注册 Python 实现类，并反射其可调用方法生成能力列表；`execute` 对应 `eager_execute`，`compile` 对应 `compilable`，`declare_launch_args` 对应 `annotated_args`，成对的 `serialize`/`deserialize` 对应 `portable`

**发现机制**:

- 复用环境变量`ASCEND_CUSTOM_OPP_PATH`指定Python custom op文件或目录路径
- `bootstrap.py`负责扫描路径并动态加载Python模块
- 支持单个`.py`文件、普通目录下的`.py`文件和包含`__init__.py`的Python包

**原型注册**:

- `register_op` 收集 required/optional/dynamic input、12 类 attr、required/dynamic output、可选的 `output_names` 和 `mutates_args`
- bridge 在同一加载事务中先注册 Python proto creator、收集生效的 canonical IR，再注册 impl runtime entry 和 Adapter creator
- 支持 Python proto-only、Python proto + impl、C++ proto + Python impl；缺少 canonical IR 的 Python impl 注册失败
- Python 原型可以覆盖同名内置原型；与已加载的同名 C++/Python 自定义算子冲突时注册失败
- 批次失败按 Adapter creator、impl runtime entry、proto creator 的逆序回滚；卸载只清理当前 loader 持有的对象

**使用示例**:
```python
from ge.custom_op import get_execute_ctx, register_op_impl


@register_op_impl(op_type="AddPythonCustomOp")
class AddPythonCustomOp:
    def execute(self, x, y, *, alpha):
        ctx = get_execute_ctx()
        z = ctx.malloc_output_tensor(0, x.shape, x.format, x.data_type)
        ...
```

加载Python自定义算子：
```bash
export ASCEND_CUSTOM_OPP_PATH=/path/to/my_custom_op.py:/path/to/custom_op_dir/
```

更多设计细节请参考[Python 自定义算子设计文档](ge_python_custom_op_design.md)。

## ES模块

ES (Eager-Style) 模块提供了函数式风格的图构建接口，详细文档请参考：[ES-PY Python 模块文档](../../../user_guides/es_graph/api/es_python.md)

## 使用示例

参考[使用es的python api构图sample](../../../../../examples/es/transformer/python/src/make_transformer_graph.py)

更多示例请参考[examples/es](../../../../../examples/es)目录下的Python用例。
