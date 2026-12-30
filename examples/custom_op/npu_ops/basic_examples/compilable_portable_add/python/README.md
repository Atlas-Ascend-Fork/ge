# Python Eager 编译型 Add：kernel 在线编译与离线序列化

## 样例概述

- 构图入口：`GE Python`（GraphBuilder + Python Session）；离线入口用同一套 Python ES 构图导出 AIR，由 `pyatc`（进程内 ATC）编译
- 算子编程语言：`Ascend C`（BiSheng 在线编译）+ `Python`（原型推导、编译、执行、序列化回调）
- 编译方式：`REG_OP 原型库、gen_esb ES wrapper 由 CMake 构建；kernel 由 Python compile 回调调用 BiSheng 生成`
- 模型下沉能力：`PortableOp`（kernel binary 随 OM 保存，另一进程加载时恢复）
- 核心链路：`Python compile → kernel binary → Python execute 经 pyACL 下发`；离线增加 `serialize → OM → deserialize`
- 与其他 sample 的区别：与 [C++ 入口](../cpp/README.md) 接口逐项对应的 Python 对照，两者都是命令式（`Compile` + `Execute` + `Serialize`/`Deserialize`），对照学习同一套回调在两种语言里的写法。用 `declare_launch_args` 交给 GE 下发的写法见 [Python 声明式地址刷新样例](../../../address_refresh/annotated_args_refresh_add/online/python/README.md)。

本样例分两步展示同一个 GE 自定义 Add 的能力。第一步，图编译阶段通过 Python `compile` 回调调用 BiSheng 编译 Ascend C 源码并保存一份二进制；图执行时，Python `execute` 回调取出二进制，经 pyACL 加载后在框架 stream 上下发 kernel。第二步，在已有 kernel 编译能力的基础上，通过 `serialize`/`deserialize` 将算子管理的编译产物随离线 OM 保存；ATC 编译时仍会调用同一份 `compile`，模型保存时调用 `serialize`，另一个进程通过 ACL 加载 OM 时调用 `deserialize` 恢复产物，随后由 `execute` 使用。两个入口共用算子实现，各自构图和编译，可独立运行。

算子接收两个连续的 ND float32 张量，形状均为 `[8192]`，计算 `z[i] = x[i] + y[i]`，与[入门 Add 样例](../../getting_started_add/README.md)的数学契约一致。

[English](README_en.md)

### 接口对照

| C++ `cpp/ge/custom_op.cpp` | 本样例 `src/ge/eager_compilable_add.py` | 作用 |
|---|---|---|
| `ShapeInferOp::InferShape` / `InferDataType` | `@register_op` + `infer_meta` | 原型与输出描述推导 |
| `CompilableOp::Compile` | `compile(x, y, z)` | 图编译期编译 kernel，保存 binary |
| `EagerExecuteOp::Execute` | `execute(x, y)` | 运行期申请输出，经 pyACL 加载 binary 并下发 |
| `PortableOp::Serialize` | `serialize() -> bytes` | 编译产物交给 GE 随 OM 保存 |
| `PortableOp::Deserialize` | `deserialize(data)` | 另一进程加载 OM 时恢复编译产物 |

## 适用场景

1. **先学习在线编译与执行。** 运行 `bash run_online.sh`。沿首次 `run_graph` 观察 `compile → execute`，确认图编译阶段生成的 binary 如何在执行阶段直接加载。
2. **再学习离线序列化与恢复（Python Portable）。** 运行 `bash run_offline.sh`。在相同的 kernel 编译机制上增加 `serialize → OM → deserialize`，观察如何通过 AIR、ATC 和 ACL，把编译产物交给另一个进程使用。
3. **C++/Python 对照学习。** 与 C++ 版本逐项对照同一组回调：`Compile`/`compile`、`Execute`/`execute`、`Serialize`/`serialize`、`Deserialize`/`deserialize`。

## 前置依赖

### CANN

- 已正确安装并配置 CANN 环境，例如执行过 `source ${ASCEND_HOME_PATH}/set_env.sh`。
- 当前环境具备 `ACL`、`GE`、`Graph`、`Ascend C` 相关头文件与库，支持 GE Python 自定义算子（`register_op`、`register_op_impl`、Eager `execute`、`compile`、Portable `serialize`/`deserialize`）、`gen_esb` 和 ASC CMake 工具链。
- 参考 [安装指导](../../../../../../docs/zh/quick_install.md) 完成 toolkit 和 ops 包安装。
- `bisheng`、`llvm-objcopy`（CANN 工具链自带，由 Python `compile` 回调调用）。
- `execute` 回调和离线 `run_model.py` 依赖 CANN 自带的 `acl` Python 包（pyACL）。离线结果校验还需要 NumPy。

### 框架与插件

- 本样例不依赖 PyTorch 或 TensorFlow。

### 环境变量

- `ASCEND_HOME_PATH`
- `DEVICE_ID`（可选，默认 `0`）
- 在线：`ASCENDC_NPU_ARCH`（可选，默认 `dav-2201`）
- 离线：`SOC_VERSION`（可选，默认 `Ascend910B1`）
- 脚本会将 OPP 根目录（在线 `output/online/`、离线 `output/offline/`）和 Python 插件目录加入 `ASCEND_CUSTOM_OPP_PATH`。

### 额外依赖

- Linux、昇腾设备和配套驱动
- `cmake`（>= 3.16）、支持 C++17 的 `g++`、Python 3、`ge.pyatc`（离线入口，CANN 自带）

## 快速运行

在 `examples/custom_op/npu_ops/basic_examples/compilable_portable_add/python` 目录下执行

### 在线 Session 编译与执行（推荐先读）

```bash
bash run_online.sh
```

该入口构建 OPP 原型库和 ES wrapper，然后用 GE Python Session 构建与入门样例相同契约的图：双输入、单节点 `PythonEagerCompilableAddCustom`，输入输出均为 `[8192]`、`DT_FLOAT`、`FORMAT_ND`。

- 首次 `run_graph` 触发图构建，其中调用 Python `compile`。回调读取 `kernel/add_custom.asc`，通过 BiSheng 编译 kernel，并保存一份非空 binary（全程恰好 1 次）。
- 执行阶段触发 Python `execute`：校验输入、申请输出，直接加载该 binary，在框架 stream 上下发（每次运行 1 次）。
- 首次运行（`x[i]=i%17, y[i]=i%7`）与再次运行（`x[i]=-(i%17)`）复用同一张图，逐元素校验全部 8192 个输出。
- 错误长度、错误 dtype 两个负例在 kernel 下发前被 `infer_meta` 拒绝。

成功时终端最后打印：

```text
PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)
[INFO] Python eager-compilable Add online sample PASS (compiled once, 2 kernel launches)
```

脚本同时校验日志中的 `PY_EAGER_COMPILE_DONE=1` 恰好 1 次（第二次运行复用编译产物）。`execute` 下发次数取决于 GE 执行路径（当前动态图路径每次运行进入回调），仅作信息输出，不作失败判定。退出码：0 全部通过，1 构建/执行/校验失败，2 前置环境缺失。运行日志保存在 `build/online/online_python.log`。

### 离线 OM 序列化与恢复

```bash
bash run_offline.sh
```

该入口使用独立的 `build/offline/` 构建目录，与在线入口互不影响。脚本依次执行：

1. 构建 C++ `REG_OP` 交付件和 ES 构图包；
2. [build_graph.py](src/build_graph.py) 用 ES GraphBuilder 导出 AIR；
3. 设置 `ASCEND_CUSTOM_OPP_PATH=<OPP根目录>:<Python插件目录>` 并调用 `python3 -m ge.pyatc`——在当前 `python3` 进程内运行 ATC，使 `compile`/`serialize` 回调与前后两步共用同一解释器。图编译期调用 Python `compile`（BiSheng 编译 kernel），保存 OM 时调用 `serialize` 把 binary 写入 OM；
4. **只保留 OPP 根目录**（移除 Python 插件目录），在独立 pyACL 进程中通过 `acl.mdl.load_from_file` 加载 OM。框架从 OM 内嵌的 Python 源码恢复算子定义，并调用 `deserialize` 恢复 binary。V1 静态下沉路径在加载期调用一次 Python `execute` 录制任务，随后两次 `acl.mdl.execute` 各重放一次已录制的任务。

第 4 步刻意不带 Python 插件目录：执行期依赖的 binary 必须来自 OM，而不是源码目录。成功时终端最后打印：

```text
PY_EAGER_OFFLINE_OM=PASS
PASS: 2 cases (first run, second run)
[INFO] Python eager-compilable Add offline sample PASS (compile+serialize with pyatc, deserialize+execute in pyacl process)
```

脚本校验 ATC 日志含 `PY_EAGER_COMPILE_DONE=1` 与 `PY_EAGER_SERIALIZE_DONE=1` 且**不含**下发标记（编译期不应执行）；执行日志含 `PY_EAGER_DESERIALIZE_DONE=1` 恰好 1 次，且**不含**编译标记（binary 应来自 OM，不得重新编译）。`execute` 下发次数在 V1 下沉路径下为加载期录制一次、之后重放已录制 task，属执行路径细节，仅作信息输出。默认使用 `Ascend910B1` 生成 OM；其他芯片可先设置 `SOC_VERSION`。

## 代码路径

1. [算子原型](proto/add_custom.h)通过 `REG_OP` 定义输入 `x`/`y`、输出 `z` 和 dtype，作为 OPP 交付件供 GE 装载，并作为 `gen_esb` 生成 ES 构图 API 的输入。
2. [Python 实现](src/ge/eager_compilable_add.py)用 `@register_op` 声明 `infer_meta`，检查两个输入均为 ND `[8192]` float32 并推导输出描述；用 `@register_op_impl` 注册 `compile`（调用 BiSheng 编译 `kernel/add_custom.asc`，按源码与目标平台散列缓存）、`execute`（校验输入、`malloc_output_tensor` 申请输出、pyACL `binary_load_from_data` → `binary_get_function` → `launch_kernel_with_host_args` 下发）、成对的 `serialize`/`deserialize`（注册期由框架校验必须成对出现）。
3. [Ascend C kernel](kernel/add_custom.asc)固定下发 8 个 block、每个 block 处理 1024 个元素，入口名 `add_custom`。
4. [在线脚本](run_online.sh)构建 OPP 原型库与 ES wrapper，把 OPP 根目录与 Python plugin 目录一起加入 `ASCEND_CUSTOM_OPP_PATH`，然后运行 [Session 自检](src/run.py)。
5. [离线脚本](run_offline.sh)构建交付件，由 [build_graph.py](src/build_graph.py) 导出 AIR、[run_model.py](src/run_model.py) 加载 OM，经 ATC 生成 OM 后在独立进程执行并校验。

## 结果与范围

| 用例 | 判定 |
|---|---|
| 在线：首次运行、再次运行 | 同一张图连续执行两组数据，检查输出个数、形状、dtype、格式和全部 8192 个元素；`compile` 恰好 1 次（`execute` 次数随执行路径变化，仅作参考）。 |
| 在线：拒绝错误长度、拒绝错误 dtype | 为其中一个输入提供错误长度或 dtype，在首次 `run_graph` 的图构建阶段被 `infer_meta` 拒绝，绝不下发 kernel。 |
| 离线：pyatc 阶段 | 日志含 `compile` 与 `serialize` 标记，不含 `execute` 标记。 |
| 离线：独立 pyacl 进程 | `deserialize` 恰好 1 次，V1 下沉路径下加载期录制一次 `execute` 后重放已录制 task，逐元素校验全部 8192 个输出；不含 `compile` 标记。 |

本样例使用固定长度、dtype 和布局，面向 GE 入图学习，与 C++ 版本共用同一数学契约和 kernel 约束（不覆盖广播、任意长度、尾块、多 dtype、非 ND、空输入）。`compile` 的文件缓存键包含源码、头文件路径、SoC 与 NPU 架构，任一变化都会重新编译。

## 目录结构

```text
python
├── CMakeLists.txt                        # OPP 原型库、ES wrapper
├── run_online.sh                         # 在线 Session 编译与执行（四项自检）
├── run_offline.sh                        # AIR -> pyatc -> OM -> 独立 pyacl 进程
├── kernel/add_custom.asc                 # compile 回调使用的 Ascend C 源码
├── proto/add_custom.h                    # REG_OP 原型
├── proto/add_custom.cc                   # gen_esb 输入（仅包含原型头）
├── python/es_custom/__init__.py          # ES 生成包的入口模板
├── src/ge/eager_compilable_add.py # register_op(infer_meta) + register_op_impl(compile/execute/serialize/deserialize)
├── src/run.py                            # 在线 Session 构图与四项自检
├── src/build_graph.py                    # 离线 ES 构图导出 AIR
└── src/run_model.py                      # 独立 pyacl 进程加载 OM 并校验
```
