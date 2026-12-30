# Ascend C 自定义 Add 的 kernel 在线编译与离线序列化

## 样例概述

本样例分两步展示同一个 GE 自定义 Add 的能力。第一步，图编译阶段通过 `CompilableOp::Compile` 读取 Ascend C 源码，调用 `aclrtc` 编译 kernel，并保存一份二进制。图执行时，`EagerExecuteOp::Execute` 取出二进制并下发 kernel。RTC 是本例使用的 kernel 编译工具，调用时机在图编译阶段。

第二步，在已有 kernel 编译能力的基础上，通过 `PortableOp` 将算子管理的编译产物随离线 OM 保存。ATC 编译时仍会调用同一份 `Compile`，模型保存时调用 `Serialize`，另一个进程通过 ACL 加载 OM 时调用 `Deserialize` 恢复产物，随后由 `Execute` 使用。两个入口共用算子实现，各自构图和编译，可独立运行。

## 适用场景

1. **先学习在线编译与执行。** 运行 `bash run_online.sh`。沿首次 `RunGraph` 观察 `Compile → Execute`，确认图编译阶段生成的 binary 如何在执行阶段直接加载。此步只需 GE Session。
2. **再学习离线序列化与恢复。** 运行 `bash run.sh`。在相同的 kernel 编译机制上增加 `Serialize → OM → Deserialize`，观察如何通过 AIR、ATC 和 ACL，把编译产物交给另一个进程使用。

## 前置依赖

### CANN

- 已正确安装并配置 CANN 环境，例如执行过 `source ${ASCEND_HOME_PATH}/set_env.sh`。
- 当前环境具备 `ACL`、`GE`、`Graph` 相关头文件与库。
- 参考 [安装指导](../../../../../../docs/zh/quick_install.md) 完成 toolkit 和 ops 包安装。

### 框架与插件

- 本样例不依赖 PyTorch 或 TensorFlow。

### 环境变量

- `ASCEND_HOME_PATH`
- `ASCEND_CUSTOM_OPP_PATH` 会在 `run.sh` 中自动追加 `output/`，而自定义算子交付件会放到 `output/op_graph/lib/linux/x86_64/` 或 `output/op_graph/lib/linux/aarch64/`

### 额外依赖

- `cmake`
- `g++`

## 快速运行

在 `examples/custom_op/npu_ops/basic_examples/compilable_portable_add/cpp` 目录下执行

### 在线 Session 编译与执行（推荐先读）

```bash
bash run_online.sh
```

该入口构建并安装自定义算子交付件，把 `output/` 加入 `ASCEND_CUSTOM_OPP_PATH`，然后用 GE Session 构建与[入门 Add 样例](../../getting_started_add/README.md)相同契约的图：双输入、单节点 `AddCustom`，输入输出均为 `[8192]`、`DT_FLOAT`、`FORMAT_ND`。

- 首次 `RunGraph` 触发图构建，其中调用 `AddCustom::Compile`。回调读取 `ge/add_custom_kernel.cpp`，通过 `aclrtc` 编译 kernel，并保存一份非空 binary。
- `RunGraph` 的执行阶段触发 `AddCustom::Execute`：直接加载该 binary，在框架 stream 上下发。
- 首次运行（`x[i]=i%17, y[i]=i%7`）与再次运行（`x[i]=-(i%17)`）复用同一张图，逐元素校验全部 8192 个输出。

成功时终端最后打印：

```text
PASS: 2 cases (first run, second run)
[INFO] Online compile sample PASS: Compile produced the [8192] binary and Execute consumed it
```

脚本同时检查日志中的机制证据：`aclrtcCompileProg succeeded`、非零 `binary data size`、同样大小的 `binary loaded successfully`，以及 8 个 block 成功下发的日志。退出码：0 全部通过，1 构建/执行/校验失败，2 前置环境缺失。运行日志保存在 `build_online/online_session.log`。在线入口使用独立的 `build_online/` 构建目录，与离线 `run.sh` 的 `build/` CMake 缓存完全隔离，两入口可任意先后顺序执行；离线脚本也会显式启用自身所需目标，无需手动清理缓存。


### 离线 OM 序列化与恢复

```bash
bash run.sh
```

离线图与在线图的数学契约相同：两个连续的 `[8192]` FP32 ND 输入 `x`、`y`，一个 `AddCustom` 节点产生 `z[i] = x[i] + y[i]`。各路输入输出均为 32768 字节。

`run.sh` 将 `output/` 加入 `ASCEND_CUSTOM_OPP_PATH`，依次导出 `output/single_add.air`、用 ATC 编译 `output/single_add.om`，然后启动独立的 ACL 进程加载 OM。默认 ATC 目标为 `Ascend910B1`；在 910B3 上运行 `SOC_VERSION=Ascend910B3 bash run.sh`。

### 分步方式

如果想手动观察各阶段产物，可执行：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCOMPILABLE_ADD_BUILD_CUSTOM_OP=ON \
  -DCOMPILABLE_ADD_BUILD_GRAPH_BUILD=ON \
  -DCOMPILABLE_ADD_BUILD_MODEL_EXEC=ON
cmake --build build -j"$(nproc)"
cmake --install build
export ASCEND_CUSTOM_OPP_PATH="$(pwd)/output:$ASCEND_CUSTOM_OPP_PATH"

cd output
../build/compilable_add_graph_build
cd ..

atc \
  --model="$(pwd)/output/single_add.air" \
  --framework=1 \
  --input_format=ND \
  --output="$(pwd)/output/single_add" \
  --soc_version="${SOC_VERSION:-Ascend910B1}"

cd build
./compilable_add_model_exec ../output/single_add.om
cd ..
```

其中 `export ASCEND_CUSTOM_OPP_PATH="$(pwd)/output:$ASCEND_CUSTOM_OPP_PATH"` 用于将自定义算子包根目录加入环境变量，随后 GE/ATC 会按 `output/op_graph/lib/<os>/<arch>/libcust_opapi.so` 规则加载交付件。

## 目录结构与关键文件

```text
cpp
├── CMakeLists.txt
├── README.md
├── run.sh
├── run_online.sh             // 在线 Session 编译与执行入口
├── ge
│   ├── add_custom_kernel.cpp // 图编译阶段读取的 Ascend C kernel 源码
│   ├── add_custom.h          // AddCustom 的唯一 proto 定义，供交付件和构图侧共用
│   ├── custom_op.cpp         // CompilableOp/PortableOp/ShapeInferOp 主流程实现
│   └── utils
│       └── compile_utils.cpp // 编译期输入 Tensor 读取、平台信息、kernel 路径等辅助逻辑
├── graph_build
│   └── main.cc               // 构图并导出 single_add.air
├── session_run
│   └── main.cc               // 在线 Session 驱动：首次 RunGraph 触发图编译生成 binary，执行阶段消费（同图两组数据）
└── model_exec
    └── main.cc               // 加载 离线 OM 模型并执行
```

重点文件：

- `ge/custom_op.cpp` 自定义算子的核心主流程，实现图编译阶段的 kernel 编译、OM 保存与加载时的产物序列化和恢复，以及输出推导和 kernel 下发；编译期按输入 Tensor 读取 `Shape/DataType/Format` 元信息。
- `ge/add_custom.h` `AddCustom` 的唯一 proto 定义；构图侧使用生成到 `output/op_graph/include/` 下的同名头文件。
- `ge/add_custom_kernel.cpp` 图编译阶段读取的 Ascend C kernel 源码。
- `ge/utils/compile_utils.cpp` 封装编译期输入 Tensor 和平台信息的读取，以及 kernel 源码路径定位。
- `graph_build/main.cc` 构建最小 Add 图并导出 `single_add.air`。
- `session_run/main.cc` 在线 Session 驱动：构建入门 Add 契约的双输入单节点 Add 图，首次 `RunGraph` 的图构建触发 RTC 编译生成 binary，执行阶段 `Execute` 直接加载该 binary，并逐元素校验两次运行的全部输出。
- `model_exec/main.cc` 加载离线 OM，检查模型输入输出描述，用同一模型执行并逐元素验证两组数据。
- `run.sh` 串起 configure、build、install、ATC 离线编译和模型执行。

## 回调顺序

| 入口 | kernel 编译与使用 |
| --- | --- |
| GE Session | 首次 `RunGraph` 的图编译阶段调用 `Compile`，执行阶段由 `Execute` 加载保存的 binary。 |
| ATC + ACL | 导出 AIR 后，ATC 在图编译阶段调用 `Compile`。保存 OM 时，`Serialize` 写入 binary；ACL 进程加载 OM 时，`Deserialize` 恢复它，供 `Execute` 下发。 |

`Compile` 和 `Execute` 都检查两路输入的固定契约。算子把一份 kernel binary 的字节写入 OM。

## 构建产物

- `output/op_graph/lib/linux/x86_64/libcust_opapi.so` Linux x86_64 环境下 GE/ATC 离线编译使用的自定义算子交付件；aarch64 环境对应 `output/op_graph/lib/linux/aarch64/libcust_opapi.so`。
  构建时完整链接 CANN 的 `libcustom_op_registry_static.a`，使 OM 加载器可以从该共享库解析算子创建器接口。
- `output/op_graph/include/add_custom.h` 构图侧可直接使用的 AddCustom proto 头文件，由构建阶段从 `ge/add_custom.h` 复制生成。
- `output/op_graph/lib/linux/x86_64/add_custom_kernel.cpp` 随交付件一起输出的 kernel 源码文件，供图编译阶段读取；aarch64 环境对应 `output/op_graph/lib/linux/aarch64/add_custom_kernel.cpp`。
- `output/single_add.air` 构图程序导出的 AIR 文件，作为 ATC 离线编译输入。
- `output/single_add.om` ATC 离线编译生成的 `.om` 离线模型文件。
- `build/compilable_add_graph_build` graph_build 程序。
- `build_online/compilable_add_session_run` 在线 Session 自检程序（`run_online.sh` 使用）。
- `build/compilable_add_model_exec` 离线 OM 模型执行程序。

## 离线结果校验

ACL 驱动检查模型有两个输入、一个输出，每路均为 `[8192]`、FP32、ND、32768 字节，然后复用同一模型执行在线入口的两组数据。两组均使用 `y[i]=i%7`，`x[i]` 分别为 `i%17` 和 `-(i%17)`。每次执行后读取全部 8192 个输出，与 host 计算的 `x[i]+y[i]` 逐元素比较。任何阶段失败均返回非零；两组均通过才打印：

```text
first run: checked all 8192 output elements against host reference
second run: checked all 8192 output elements against host reference
PASS: 2 cases (first run, second run)
```

检查 `output/single_add.air` 和 `output/single_add.om`，以及驱动打印的 `Input[0]`、`Input[1]` 和 `Output[0]` 描述行。在 ATC 阶段查找 `aclrtcCompileProg succeeded`、非零 `binary data size` 和 `Serialize completed`；在 ACL 阶段查找 `Deserialize completed`、`binary loaded successfully` 和 `kernel launched successfully with block_num: 8`。保留自定义算子实现库供加载，恢复的是编译产物，不是实现库。

若失败，优先检查：

- `ASCEND_HOME_PATH` 是否已设置并已正确 `source` CANN 环境。
- `atc` 是否可用。
- `output/op_graph/lib/<os>/<arch>/libcust_opapi.so`、`output/op_graph/lib/<os>/<arch>/add_custom_kernel.cpp` 以及 `output/op_graph/include/add_custom.h` 是否已生成。
- 当前 `soc_version` 是否与实际环境一致，`run.sh` 默认使用 `Ascend910B1`。
- 若 ATC 报告 `Initialize custom and builtin sub-information library failed`，检查此前的 FE 日志以定位初始化失败的子库，并确认已加载对应的 CANN toolkit 和 ops 包环境。

## 注意事项 / 限制

- `build/compilable_add_model_exec` 需要以位置参数传入模型路径。
- `run.sh` 会自动将 `ASCEND_CUSTOM_OPP_PATH` 追加为 `output/`，以便 `ATC 离线编译` 按 `op_graph/lib/<os>/<arch>/` 目录规范加载 `libcust_opapi.so`。
- 本例只保存一份 binary，kernel 固定为 FP32 ND `[8192]`，8 个 block，每个 block 1024 个元素；不支持广播、其他长度、dtype 或格式。
- 当前 sample 依赖已安装的 CANN toolkit 头文件，并直接通过 `OpCompileContext::GetInputTensor` 读取编译期输入。

## 附录

### 参考文档

- RTC 工具参考：[Ascend C 算子即时编译](https://www.hiascend.com/document/detail/zh/CANNCommunityEdition/900beta2/opdevg/Ascendcopdevg/atlas_ascendc_10_00040.html)
- ATC 离线编译参考：[ATC 工具使用指南](https://www.hiascend.com/document/detail/zh/CANNCommunityEdition/900beta2/devaids/atctool/atlasatc_16_0003.html)
