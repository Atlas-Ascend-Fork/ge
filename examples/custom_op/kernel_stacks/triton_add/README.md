# Triton 算子接入 GE

[English](./README_en.md)

本样例通过 GE Session 原生构图执行 Triton Add：Triton-Ascend 预编译 `add_kernel.npubin`，GE 交付件在 `EagerExecuteOp::Execute` 中加载二进制并下发。图为 `Data + Data -> AddCustom`，每个输入为连续的 `[8192]` FP32 ND 张量。不依赖 TensorFlow，也不生成离线 OM。

## 前置依赖

- Linux、支持 Triton-Ascend 的昇腾 NPU、CANN Toolkit 和 ops 包；运行前加载 Toolkit 的 `set_env.sh`。
- CMake 3.16 或更高版本、`g++`、Python 3。
- 生成 `npubin` 和自动检测 FFTS 配置需要 `torch`、`torch_npu` 和 [Triton-Ascend](https://gitcode.com/Ascend/triton-ascend)。

## GE Session 原生入口（不依赖 TensorFlow）

在本样例目录执行：

```bash
# 使用样例专用缓存，避免选到其他编译配置下生成的同名 npubin。
export TRITON_CACHE_DIR="$(pwd)/triton_cache"
python3 add_custom_kernel/add_custom_kernel.py
bash ge/run_session.sh
```

`run_session.sh` 优先使用 `TRITON_ADD_NPUBIN` 指定的绝对路径，否则在 `TRITON_CACHE_DIR`（默认 `~/.triton/cache`）搜索 `add_kernel.npubin`：恰好一个时选用；没有或找到多个（共用缓存中常有其他样例、设备或 Triton 版本生成的同名文件）时脚本列出候选并以 1 退出，需显式设置 `TRITON_ADD_NPUBIN`，或按上面的方式用样例专用缓存重新生成，不会任取一个再用当前环境去猜它的 FFTS 配置。脚本构建 GE 交付件和 Session 驱动，将 `ge/output` 加入 `ASCEND_CUSTOM_OPP_PATH`。可以用 `DEVICE_ID` 指定设备。本样例和 TensorFlow 样例注册了同名的 `AddCustom`，请勿将两者的 OPP 路径同时加入同一进程。

脚本用 `ge/probe_ffts.py` 根据当前编译目标和 Triton 配置判断是否传 `ffts_addr`。请在生成 `npubin` 的同一环境中运行；若使用其他环境生成的产物，根据它的实际编译配置显式设置 `TRITON_ADD_FFTS_ADDR=1` 或 `0` 跳过检测，不要按设备型号猜测。探测失败（缺少 `torch`、`torch_npu`、Triton-Ascend，或取不到编译目标）时脚本原样打印探测输出并以 1 退出，不会默认当作 False。启用 FFTS 时，GE 侧通过 `aclrtGetHardwareSyncAddr` 获取 C2C 控制区地址并放在 kernel 参数首位；未启用时省略此参数。

| `TRITON_ADD_FFTS_ADDR` | kernel 参数布局 |
| --- | --- |
| `1` | `{ffts_addr, sync_block_lock, workspace_addr, x, y, z, n, gx, gy, gz}` |
| `0` | `{sync_block_lock, workspace_addr, x, y, z, n, gx, gy, gz}` |

若下发失败或输出校验不通过，先检查是否选中了正确的 `npubin`，以及 `TRITON_ADD_ARGS_LAYOUT` 是否与其编译配置一致。

## 验证结果

- `TRITON_ADD_ARGS_LAYOUT` 报告当前参数布局；`TRITON_ADD_EXECUTE_LAUNCHED=1` 记录下发所用的 `npubin` 路径。
- Session 驱动在同一张图上运行两组输入，每组均对照 Host 参考结果检查全部 8192 个输出。回调标记条数取决于 GE 执行路径（默认 V1 静态路径首次运行录制任务、第二次重放），仅作参考输出，不作失败判定。
- `npubin` 二进制在首次 `Execute` 时加载并缓存；kernel 任务异步下发后仍被已录制的任务引用，因此不在下发后立即卸载，取核函数失败时则立即卸载并返回失败。驱动在图卸载、会话销毁后、`GEFinalize` 前调用交付件导出的 `ReleaseTritonAddKernelBinary` 卸载，为此 Session 驱动直接链接 `libcust_opapi.so`。
- 全部通过时输出 `Triton Add GE Session sample PASS`。

## 关键文件

| 文件 | 用途 |
| --- | --- |
| `add_custom_kernel/add_custom_kernel.py` | 实现 Triton Add 并生成 `npubin` |
| `ge/src/add_custom.h` | GE 原生构图使用的 `REG_OP(AddCustom)` 原型 |
| `ge/src/custom_op.cpp` | GE 自定义算子注册、输出推导、加载和下发 Triton kernel；缓存 `npubin` 句柄并导出 `ReleaseTritonAddKernelBinary` |
| `ge/session_run/main.cc` | GE Session 构图、执行和结果校验；会话销毁后卸载 `npubin` 二进制 |
| `ge/CMakeLists.txt` | 把 `libcust_opapi.so` 直接输出到 `output/op_graph/lib/<os>/<arch>/`（不另存副本）并链接给 Session 驱动，安装 `REG_OP` 头文件与驱动 |
