# HostCpu Add Custom Op Sample

## Overview

This sample implements `AddCustom` as a **complete custom op that registers both Device and HostCPU backends**, and verifies the same op implementation along three trigger paths:

- `REG_OP(AddCustom)` registers a dedicated op type;
- The HostCPU backend (`HostCpuExecuteOp`) performs float/float16 vector addition on the host. It has two trigger paths: `ConstantFoldingPass` calls it at compile time when all inputs are constants (scenario 1), and `HostcpuEngineUpdatePass` schedules small dynamic-shape graphs to it at run time (scenario 2);
- The Device backend (`EagerExecuteOp`) compiles the Ascend C kernel (`add_custom.asc`) with RTC at first execution and launches it on the NPU (scenario 3).

| Scenario | Graph | Trigger | Executed callback | When |
| --- | --- | --- | --- | --- |
| 1 Constant folding | `Const(1.0)` + `Const(2.0)` → `AddCustom` | All inputs are constants; `ConstantFoldingPass` calls the HostCpu backend and replaces the node with a `Const` | `HostCpuExecuteOp::Execute` | Compile time (`AddGraph`) |
| 2 Runtime Host scheduling | `Sub(x, y)` → `AddCustom` → `Sub(dynamic input)`, dynamic graph, 4 elements | `HostcpuEngineUpdatePass` hits (dynamic graph + shape ≤ 8) and schedules the op to HostCPU | `HostCpuExecuteOp::Execute` | Run time (`RunGraph`) |
| 3 Device execution | `Data x` + `Data y` → `AddCustom`, static graph, 1024 elements | A static large shape does not trigger Host scheduling, so the Device backend runs | `EagerExecuteOp::Execute` | Run time (`RunGraph`) |

## Prerequisites

- Refer to the [Installation Guide](../../../../../docs/en/quick_install.md) to install the `toolkit` and `ops` packages.
- Set the environment variables (assuming that the packages are installed in `/usr/local/Ascend/`):
  ```bash
  source /usr/local/Ascend/cann/set_env.sh
  ```

## Quick Run

Run in `examples/custom_op/host_cpu_ops/host_cpu_add/cpp`:

```bash
bash run.sh
```

By default, all three scenarios are run. You can also specify a single scenario:

```bash
bash run.sh --scenario=fold     # Run scenario 1 only
bash run.sh --scenario=host     # Run scenario 2 only
bash run.sh --scenario=device   # Run scenario 3 only
bash run.sh --scenario=all      # Run all three scenarios (default)
```

The script configures, builds, and installs. Expected output includes:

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

This is an example from one run. The number of `InferShape` log lines in Scenario 2 depends on the GE execution path.

## Scenario Details

### Scenario 1: Constant folding

`session_run/main.cc` creates two 1-element `Const` nodes (1.0 and 2.0) with `EsGraphBuilder::CreateConst` and feeds them directly into `AddCustom`. `AddGraph` triggers graph compilation. The default GE optimization level is `O3` with constant folding enabled, so `ConstantFoldingPass` finds that `AddCustom` has all-constant inputs and a registered HostCpu backend, calls `HostCpuExecuteOp::Execute` at compile time to compute 3.0, and replaces the `AddCustom` node with a `Const`. The op is not executed again during `RunGraph`.

What to verify: the output shape is `[1]` and the value is 3. You can also confirm the folding took effect as follows.

Enable graph dumping:

```bash
export DUMP_GE_GRAPH=2
```

Open `ge_onnx_*_AfterInfershape.pbtxt`; the graph should no longer contain the `AddCustom` node (folded into `Const`).

Or enable logs:

```bash
export ASCEND_SLOG_PRINT_TO_STDOUT=1
export ASCEND_GLOBAL_LOG_LEVEL=0
```

Search for `Constant folding computation for node` in the logs; `return code: 0` indicates success.

### Scenario 2: Runtime Host scheduling

Small-shape (4 elements) dynamic graph: inputs `x` and `y` carry the `_host_tensor` attribute, the graph sets `_graph_unknown_flag`, and `AddCustom` is preceded and followed by a `Sub`, whose other input is a dynamic-shape (`-1`) `Data`. `HostcpuEngineUpdatePass` detects that `AddCustom` registers both HostCPU and Device backends, the graph is dynamic, and the input/output shapes are small (4 ≤ 8), so it schedules the op to HostCPU and `RunGraph` calls back `HostCpuExecuteOp::Execute`.

What to verify: the output shape is `[4]` with values `6 8 10 12`. With `x[i] = i + 1`, `y[i] = i + 5`, and `dynamic[i] = -y[i]`, the output is `(x - y) + y - dynamic = x + y`.

### Scenario 3: Device execution

Static graph with a large shape (1024 elements): `HostcpuEngineUpdatePass` does not trigger, so `AddCustom` runs through the Device backend `EagerExecuteOp::Execute`. On first execution, `RtcKernelLoader` compiles and loads `add_custom.asc` with the arch dynamically detected from the current device; the args are allocated on the device through `MallocReadOnlyDevArgs` and the kernel is launched via `aclrtLaunchKernelV2`. Subsequent executions reuse the loaded kernel handle.

What to verify: the output shape is `[1024]` and the first 10 values are `6 8 10 … 24` (that is, `x[i] + y[i]`).

## Key Files

```text
host_cpu_add/cpp
├── CMakeLists.txt
├── run.sh
├── add_custom_kernel
│   ├── add_custom.asc            // Ascend C vector-add kernel source, compiled by RTC at runtime
│   └── add_custom_kernel.h       // Kernel name and block size constants
├── ge
│   ├── add_custom_ir.h           // REG_OP(AddCustom) IR definition
│   ├── add_custom_ir.cc          // op proto library for add_es_library ES wrapper generation
│   ├── custom_op.cpp             // Device / HostCPU backend implementations and registration
│   └── utils
│       ├── rtc_kernel_loader.h   // RTC kernel loader (compile + binary load)
│       ├── rtc_kernel_loader.cpp
│       └── log.h
└── session_run
    └── main.cc                   // Three scenarios with ES graph construction (es::AddCustom) and Session::RunGraph
```

## Implementation Steps

`AddCustom` in `ge/custom_op.cpp` is the core shared by all three scenarios:

- `REG_OP(AddCustom)` registers a dedicated op type with inputs/outputs `x`/`y`/`z`, supporting `DT_FLOAT` and `DT_FLOAT16`.
- At build time, `add_es_library` (based on `add_custom_op_proto`) generates the `es_custom` wrapper library, and `session_run` keeps the ES-style graph construction with `es::AddCustom`.
- `HostCpuExecuteOp::Execute` (HostCPU backend): performs float/float16 vector addition on the host. Scenario 1 calls it from `ConstantFoldingPass` at compile time, and scenario 2 calls it at run time after `HostcpuEngineUpdatePass` scheduling; both paths enter the same callback.
- `EagerExecuteOp::Execute` (Device backend): on first execution, `RtcKernelLoader` compiles and loads `add_custom.asc` with the arch dynamically detected from the current device; the args are allocated on the device through `MallocReadOnlyDevArgs` and the kernel is launched via `aclrtLaunchKernelV2`. Subsequent executions reuse the loaded kernel handle.
- `ShapeInferOp` copies input shape and dtype to the output.
- Both backends are registered via `REG_OP_BACKEND(AddCustom, "AddCustom", OpBackend::kDevice)` and `REG_OP_BACKEND(AddCustom, "AddCustom", OpBackend::kHostCPU)`.

## Notes

- `run.sh` appends `output/` to `ASCEND_CUSTOM_OPP_PATH`; `add_custom.asc` is installed next to `libcust_opapi.so` so that the RTC loader can read it at runtime.
- Scenario 1 depends on the constant folding switch (enabled by GE default); `[HostCpuExecuteOp] Execute for AddCustom` appears during `AddGraph`, and the op is not executed again during `RunGraph`.
