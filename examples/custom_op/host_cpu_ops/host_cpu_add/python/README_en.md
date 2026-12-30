# HostCpu Add Custom Op Python Sample

## Overview

This sample registers the custom operator `AddCustom` with dual Python backend implementations and verifies the same implementation along three trigger paths. The HostCpu backend performs the elementwise add directly on host memory and has two trigger paths: `ConstantFoldingPass` calls it at compile time when all inputs are constants (scenario 1), and `HostcpuEngineUpdatePass` schedules small dynamic-shape graphs to it at run time (scenario 2). The device backend launches the PyPTO kernel through the zero-copy tensor bridge, and static large-shape graphs take that path (scenario 3).

| Scenario | Graph | Trigger | Executed callback | When |
| --- | --- | --- | --- | --- |
| 1 Constant folding | `Const(1.0)` + `Const(2.0)` → `AddCustom` | All inputs are constants; `ConstantFoldingPass` calls the HostCpu callback and replaces the node with a `Const` | `execute` + `OpBackend.HOST` | Compile time (`add_graph`) |
| 2 Runtime Host scheduling | `Sub(x, y)` → `AddCustom` → `Sub(dynamic input)`, dynamic graph, 4 elements | `HostcpuEngineUpdatePass` hits (dynamic graph + shape ≤ 8) and schedules the op to HostCpu | `execute` + `OpBackend.HOST` | Run time (`run_graph`) |
| 3 Device execution | `Data x` + `Data y` → `AddCustom`, static graph, 1024 elements | A static large shape does not trigger Host scheduling, so the device implementation runs | `execute` + `OpBackend.DEVICE` | Run time (`run_graph`) |

## Prerequisites

### CANN

- Follow the [Installation Guide](../../../../../docs/en/quick_install.md#1-environment-preparation) to install the `toolkit` and `ops` packages.
- `cmake`, `python3` and a working `pip` are required.
- Set the environment variables (assuming that the packages are installed in `/usr/local/Ascend/`):

  ```bash
  source /usr/local/Ascend/cann/set_env.sh
  ```

- The GE Python package loads `pybind11`-based precompiled binary components at run time (such as `ge.custom_op` and `ge.runtime`). The CANN package prioritizes artifacts matching the current Python version; if no matching artifact exists, it automatically enters the fallback compilation flow, which requires `pybind11` in the current Python environment (`python3 -m pip install pybind11`).

### Frameworks and Plugins

- The device (PyPTO) path requires `PyTorch` and `torch_npu`. The op plugin imports these dependencies when it is loaded, so all three scenarios need them; `run.sh` checks them before running:

  ```bash
  python3 -c "import torch, torch_npu, pypto, torchair; from torchair.llm_datadist import create_npu_tensors"
  ```

References:

- [Ascend Extension for PyTorch](https://gitcode.com/Ascend/pytorch)
- [Ascend Extension for PyTorch Community Guide](https://hiascend.com/document/redirect/Pytorch-index)

- If importing `pypto` fails because `importlib.metadata` is missing, use a Python environment supported by your CANN toolkit that provides the module.

## Quick Run

Run in `examples/custom_op/host_cpu_ops/host_cpu_add/python`:

```bash
bash run.sh
```

All three scenarios run by default. Use `--scenario` to run a single one:

```bash
bash run.sh --scenario=fold     # Scenario 1 only
bash run.sh --scenario=host     # Scenario 2 only
bash run.sh --scenario=device   # Scenario 3 only
bash run.sh --scenario=all      # All three scenarios (default)
```

Select the NPU through `DEVICE_ID` (`0` by default). Exit codes: 0 all passed, 1 build/execution/verification failure, 2 missing prerequisites (a required command, `ASCEND_HOME_PATH`, or the torch/torch_npu/pypto/torchair dependencies). Expected output includes:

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

## Scenario Details

### Scenario 1: Constant folding

`src/run.py` creates two 1-element `Const` nodes (1.0 and 2.0) with `GraphBuilder.create_const_float` and feeds them directly into `AddCustom`. `add_graph` triggers graph compilation. The default GE optimization level is `O3` with constant folding enabled, so `ConstantFoldingPass` finds that `AddCustom` has all-constant inputs and a registered HostCpu implementation, calls back `execute` (`OpBackend.HOST`) at compile time to compute 3.0, and replaces the `AddCustom` node with a `Const`. The op is not executed again during `run_graph`.

What to verify: the output shape is `[1]` and the value is 3.0. You can also confirm the folding took effect as follows.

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

Small-shape (4 elements) dynamic graph: inputs `x` and `y` carry the `_host_tensor` attribute, the graph sets `_graph_unknown_flag`, and `AddCustom` is preceded and followed by a `Sub`, whose other input is a dynamic-shape (`-1`) `Data`. `HostcpuEngineUpdatePass` detects the small input/output shape of `AddCustom` (4 ≤ 8), finds the Python HostCpu implementation through `CustomOpFactory`, and calls back `execute` (`OpBackend.HOST`).

What to verify: the output shape is `[4]` with values `6.0 8.0 10.0 12.0`. With `x[i] = i + 1`, `y[i] = i + 5`, and `dynamic[i] = -y[i]`, the output is `(x - y) + y - dynamic = x + y`.

### Scenario 3: Device execution

Static graph with a large shape (1024 elements): `HostcpuEngineUpdatePass` does not trigger, so the device implementation of `AddCustom` (`execute` + `OpBackend.DEVICE`) takes effect. It launches the PyPTO kernel under device-wide synchronization through the zero-copy bridge; the kernel is JIT compiled by `@pypto.jit` on the first device callback and the compilation result is cached in-process.

What to verify: the output shape is `[1024]` and the first 10 values are `6.0 8.0 … 24.0` (that is, `x[i] + y[i]`).

## Key Files

```text
host_cpu_add/python
├── CMakeLists.txt         // Builds the custom OPP registry library and the ES Python API (gen_esb)
├── run.sh                 // Checks PyPTO dependencies, builds the ES API and runs all three scenarios
├── proto
│   ├── add_custom.h       // C++ graph prototype of AddCustom (input of gen_esb)
│   └── add_custom.cc      // Proto compilation unit (OP_PROTO_LIB)
└── src
    ├── pypto_add_kernel.py // @pypto.jit elementwise add kernel (shared by the device path)
    ├── run.py              // Graph construction and Session.run_graph for all three scenarios
    └── ge
        └── add_custom.py   // AddCustom prototype, infer_meta, HostCpu/device execute callbacks and the zero-copy bridge
```

## Implementation Steps

`src/ge/add_custom.py` is the core shared by all three scenarios:

- `@register_op(op_type="AddCustom")` registers the prototype and `infer_meta`; the output metadata is derived from the shape/dtype checks of the two inputs.
- `@register_op_impl(op_type="AddCustom")` declares both backend implementations in one class:
  - `execute` + `@register_kernel(backend=OpBackend.HOST)`: the HostCpu backend. It obtains the `HostCpuOpExecutionContext` through `get_execute_ctx()`, allocates the output with `malloc_output_tensor`, and reads or writes host memory through `ctypes` at `Tensor.addr` for the float32 addition. The Python sample supports float32 only. The C++ sample also supports float16. Scenario 1 calls it from `ConstantFoldingPass` at compile time, and scenario 2 calls it at run time after `HostcpuEngineUpdatePass` scheduling; both paths enter the same callback.
  - `execute` + `@register_kernel(backend=OpBackend.DEVICE)`: the device backend. It launches the PyPTO kernel under device-wide synchronization through the zero-copy bridge.
- `src/run.py` runs the three scenarios in two separate GE life cycles: scenario 1 is initialized with the default options (the folded graph is a bare Const and must take the default static execution path), while scenarios 2/3 are initialized with `ge.exec.static_model_ops_lower_limit=-1` so the execute callback runs on every graph execution with real input data. The two option sets are mutually exclusive and must not share one Session.

## Notes

- `run.sh` sets `ASCEND_CUSTOM_OPP_PATH` to `output:src/ge`: the former exposes the C++ proto to GE, and the latter lets the Python custom-op loader discover the plugin.
- `run.sh` sets `PYTHONPATH` to the ES Python package directory and `src` (the plugin imports `pypto_add_kernel` from it), and points `LD_LIBRARY_PATH` at `build/es_output/lib64`.
- Scenario 1 depends on the constant folding switch (enabled by GE default); `[Python] HostCpu execute for AddCustom` appears during `add_graph`, and the op is not executed again during `run_graph`.
- Scenario 2 depends on dynamic shape and small-shape propagation; keep the `_host_tensor` and `_graph_unknown_flag` attributes, otherwise `AddCustom` is not scheduled to HostCpu.
- The PyPTO kernel is annotated with a fixed 1024-element shape, so scenario 3 inputs must contain exactly 1024 elements.
- Scenario 1 must not carry `ge.exec.static_model_ops_lower_limit=-1`: the option sends the Const-only folded graph to the RT2/hybrid executor, whose `CopyOutputs` calls `aclrtMemcpy(DEVICE_TO_HOST)` on the host-side constant output and fails with `E19999`. Scenario 3 requires that option, so the two run in separate GE life cycles.
- Scenario 3 relies on `ge.exec.static_model_ops_lower_limit=-1` to force the RT2 dynamic execution path: PyPTO kernels can only be launched on the current torch stream and cannot join the GE task stream, so the callback must execute immediately under device-wide synchronization, which requires the callback to fire after the input data is ready. Without this option, the default static sink path invokes the device callback once during task generation (before inputs are written), the kernel computes on unprepared data, and the output is all zeros.
- Python import order requires `import torch` / `import torch_npu` before `import pypto`; otherwise `libc10.so` static TLS errors may occur (`src/ge/add_custom.py` already follows this order).
