# Integrate a Triton Operator with GE

[中文](./README.md)

This sample runs Triton Add in a native GE Session graph. Triton-Ascend compiles `add_kernel.npubin` ahead of time; the GE deliverable loads and launches it from `EagerExecuteOp::Execute`. The graph is `Data + Data -> AddCustom`, with two contiguous `[8192]` FP32 ND inputs. It requires no TensorFlow and does not produce an offline OM.

## Prerequisites

- Linux, an Ascend NPU supported by Triton-Ascend, the CANN Toolkit, and the ops packages. Source the Toolkit `set_env.sh` before running.
- CMake 3.16 or later, `g++`, and Python 3.
- Building the `npubin` and automatically detecting the FFTS configuration require `torch`, `torch_npu`, and [Triton-Ascend](https://gitcode.com/Ascend/triton-ascend).

## GE Session native entry (no TensorFlow required)

Run from this sample directory:

```bash
# Use a dedicated cache to avoid picking up an npubin from another build.
export TRITON_CACHE_DIR="$(pwd)/triton_cache"
python3 add_custom_kernel/add_custom_kernel.py
bash ge/run_session.sh
```

`run_session.sh` uses the absolute path in `TRITON_ADD_NPUBIN` if set, or searches `TRITON_CACHE_DIR` (`~/.triton/cache` by default) for `add_kernel.npubin`: a single match is used, while no match or several matches (a shared cache often holds same-named files from other samples, devices, or Triton versions) makes the script list the candidates and exit with 1. Set `TRITON_ADD_NPUBIN` explicitly, or regenerate the file under a dedicated cache as shown above; the script never picks one arbitrarily and then guesses its FFTS setting from the current environment. It builds the GE deliverable and Session runner, then adds `ge/output` to `ASCEND_CUSTOM_OPP_PATH`. Use `DEVICE_ID` to select the device. Both samples register `AddCustom`; do not load their OPP packages into the same process.

`ge/probe_ffts.py` checks the current compilation target and Triton configuration to decide whether to pass `ffts_addr`. Run it in the same environment used to build the `npubin`. For a binary from a different environment, set `TRITON_ADD_FFTS_ADDR=1` or `0` according to its actual build configuration rather than guessing from the device model. When the probe fails (`torch`, `torch_npu`, or Triton-Ascend missing, or the compilation target unavailable), the script prints the probe output as is and exits with 1; it never falls back to `False`. With FFTS enabled, GE obtains the C2C control region address through `aclrtGetHardwareSyncAddr` and passes it as the first kernel argument. With FFTS disabled, this argument is omitted.

| `TRITON_ADD_FFTS_ADDR` | Kernel argument layout |
| --- | --- |
| `1` | `{ffts_addr, sync_block_lock, workspace_addr, x, y, z, n, gx, gy, gz}` |
| `0` | `{sync_block_lock, workspace_addr, x, y, z, n, gx, gy, gz}` |

If the launch or output checks fail, confirm that the runner picked up the intended `npubin` and that `TRITON_ADD_ARGS_LAYOUT` matches its build configuration.

## Verification

- `TRITON_ADD_ARGS_LAYOUT` reports the selected argument layout; `TRITON_ADD_EXECUTE_LAUNCHED=1` records the path to the `npubin` used for the launch.
- The Session runner uses two data sets on the same graph and compares all 8192 outputs per run against the host reference. On the default V1 static path the task is recorded in `Execute` on the first run and replayed on the second; the callback count depends on the execution path and is reported for reference only.
- The `npubin` binary is loaded and cached on the first `Execute`. Recorded tasks keep referencing it after the asynchronous launch, so it is not unloaded right after the launch; if fetching the kernel function fails, it is unloaded immediately and the op fails. After the graph is removed and the session destroyed, and before `GEFinalize`, the runner calls `ReleaseTritonAddKernelBinary` exported by the deliverable to unload it, which is why the Session runner links `libcust_opapi.so` directly.
- On success the script prints `Triton Add GE Session sample PASS`.

## Key files

| File | Purpose |
| --- | --- |
| `add_custom_kernel/add_custom_kernel.py` | Implements Triton Add and produces the `npubin` |
| `ge/src/add_custom.h` | Defines `REG_OP(AddCustom)` for native GE graph construction |
| `ge/src/custom_op.cpp` | Registers the GE custom operator, infers its output, and loads and launches the Triton kernel; caches the `npubin` handle and exports `ReleaseTritonAddKernelBinary` |
| `ge/session_run/main.cc` | Builds and runs the GE Session graph, checks results, and unloads the `npubin` binary after the session is destroyed |
| `ge/CMakeLists.txt` | Outputs `libcust_opapi.so` directly under `output/op_graph/lib/<os>/<arch>/` (no separate copy) and links it into the Session runner; installs the `REG_OP` header and the runner |
