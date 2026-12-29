# Python Eager Compilable Add: Online Kernel Compilation and Offline Serialization

## Overview

- Graph entry: `GE Python` (GraphBuilder + Python Session); the offline entry exports AIR with the same Python ES builder and compiles it with `pyatc` (in-process ATC)
- Operator languages: `Ascend C` (compiled online by BiSheng) + `Python` (prototype inference, compile, execute, serialize callbacks)
- Build: `REG_OP proto library and gen_esb ES wrapper are built by CMake; the kernel is produced by the Python compile callback invoking BiSheng`
- Model sinking: `PortableOp` (the kernel binary is saved with the OM and restored by another process)
- Core pipeline: `Python compile → kernel binary → Python execute launches through pyACL`; offline adds `serialize → OM → deserialize`
- Difference from other samples: this is the Python counterpart of the [C++ entry](../cpp/README_en.md) with a one-to-one callback mapping. Both are imperative (`Compile` + `Execute` + `Serialize`/`Deserialize`). The [Python declarative address refresh sample](../../../address_refresh/annotated_args_refresh_add/online/python/README_en.md) shows how to hand off the launch to GE through `declare_launch_args`.

The sample shows the same GE custom Add in two steps. First, the Python `compile` callback invoked during graph compilation calls BiSheng to compile the Ascend C source and keeps one binary. At execution time the Python `execute` callback takes that binary, loads it through pyACL, and launches the kernel on the framework stream. Second, on top of kernel compilation, `serialize`/`deserialize` save the operator-owned compiled artifact with the offline OM. ATC still calls the same `compile`, calls `serialize` when the model is saved, and another process calls `deserialize` when it loads the OM through ACL; `execute` then uses the restored binary. Both entries share the operator implementation and build their own graphs, so they run independently.

The operator takes two contiguous ND float32 tensors of shape `[8192]` and computes `z[i] = x[i] + y[i]`, the same mathematical contract as the [getting-started Add sample](../../getting_started_add/README_en.md).

[中文](README.md)

### Interface mapping

| C++ `cpp/ge/custom_op.cpp` | This sample `src/ge/eager_compilable_add.py` | Purpose |
|---|---|---|
| `ShapeInferOp::InferShape` / `InferDataType` | `@register_op` + `infer_meta` | Prototype and output descriptor inference |
| `CompilableOp::Compile` | `compile(x, y, z)` | Compile the kernel during graph compilation and keep the binary |
| `EagerExecuteOp::Execute` | `execute(x, y)` | Allocate the output at run time, load the binary through pyACL and launch |
| `PortableOp::Serialize` | `serialize() -> bytes` | Hand the compiled artifact to GE to save with the OM |
| `PortableOp::Deserialize` | `deserialize(data)` | Restore the compiled artifact when another process loads the OM |

## When to use

1. **Learn online compilation and execution first.** Run `bash run_online.sh`. Follow the first `run_graph` through `compile → execute` and see how the binary produced during graph compilation is loaded directly at execution time.
2. **Then learn offline serialization and recovery (Python Portable).** Run `bash run_offline.sh`. On top of the same kernel compilation mechanism, add `serialize → OM → deserialize` and see how AIR, ATC, and ACL hand the compiled artifact to another process.
3. **Compare C++ and Python side by side.** Map the same set of callbacks one by one: `Compile`/`compile`, `Execute`/`execute`, `Serialize`/`serialize`, `Deserialize`/`deserialize`.

## Prerequisites

### CANN

- A correctly installed and configured CANN environment, for example after `source ${ASCEND_HOME_PATH}/set_env.sh`.
- Headers and libraries for `ACL`, `GE`, `Graph`, and `Ascend C`, with GE Python custom operator support (`register_op`, `register_op_impl`, Eager `execute`, `compile`, Portable `serialize`/`deserialize`), `gen_esb`, and the ASC CMake toolchain.
- See the [installation guide](../../../../../../docs/en/quick_install.md) for toolkit and ops package installation.
- `bisheng` and `llvm-objcopy` (shipped with the CANN toolchain, invoked by the Python `compile` callback).
- The `execute` callback and offline `run_model.py` require the `acl` Python package (pyACL) shipped with CANN. Offline result verification also requires NumPy.

### Frameworks and plugins

- This sample does not depend on PyTorch or TensorFlow.

### Environment variables

- `ASCEND_HOME_PATH`
- `DEVICE_ID` (optional, default `0`)
- Online: `ASCENDC_NPU_ARCH` (optional, default `dav-2201`)
- Offline: `SOC_VERSION` (optional, default `Ascend910B1`)
- The scripts add the OPP root (`output/online/` or `output/offline/`) and the Python plugin directory to `ASCEND_CUSTOM_OPP_PATH`.

### Additional requirements

- Linux, an Ascend device, and the matching driver
- `cmake` (>= 3.16), a C++17 `g++`, Python 3, `ge.pyatc` (offline entry, shipped with CANN)

## Quick start

Run from `examples/custom_op/npu_ops/basic_examples/compilable_portable_add/python`.

### Online Session compilation and execution (read first)

```bash
bash run_online.sh
```

This entry builds the OPP proto library and the ES wrapper, then uses a GE Python Session to build the same graph contract as the getting-started sample: two inputs, one `PythonEagerCompilableAddCustom` node, with inputs and outputs all `[8192]`, `DT_FLOAT`, `FORMAT_ND`.

- The first `run_graph` triggers graph building, which calls the Python `compile` callback. The callback reads `kernel/add_custom.asc`, compiles the kernel with BiSheng, and keeps a non-empty binary (exactly once for the whole run).
- The execution stage triggers the Python `execute` callback: it validates the inputs, allocates the output, loads that binary directly, and launches on the framework stream (once per run).
- The first run (`x[i]=i%17, y[i]=i%7`) and the second run (`x[i]=-(i%17)`) reuse the same graph and check every one of the 8192 outputs element by element.
- Two negative cases (wrong length, wrong dtype) are rejected by `infer_meta` before any kernel launch.

On success the terminal ends with:

```text
PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)
[INFO] Python eager-compilable Add online sample PASS (compiled once, 2 kernel launches)
```

The script also verifies `PY_EAGER_COMPILE_DONE=1` exactly once (the second run reuses the compiled artifact). The `execute` launch count depends on the GE execution path (the current dynamic path enters the callback on every run), so it is reported for reference only and is not a failure condition. Exit codes: 0 all passed, 1 build/execution/verification failure, 2 missing prerequisites. The log is saved to `build/online/online_python.log`.

### Offline OM serialization and recovery

```bash
bash run_offline.sh
```

This entry uses its own `build/offline/` directory and does not interfere with the online entry. The script runs:

1. Build the C++ `REG_OP` deliverables and the ES graph package.
2. [build_graph.py](src/build_graph.py) exports the AIR with the ES GraphBuilder.
3. Set `ASCEND_CUSTOM_OPP_PATH=<OPP root>:<Python plugin directory>` and run `python3 -m ge.pyatc`, which runs ATC inside the current `python3` process so the `compile`/`serialize` callbacks share the interpreter used by the other steps. Graph compilation calls the Python `compile` callback (BiSheng compiles the kernel); saving the OM calls `serialize` to write the binary into the OM.
4. **Keep only the OPP root** (drop the Python plugin directory) and load the OM with `acl.mdl.load_from_file` in a separate pyACL process. The framework restores the operator definition from the Python source embedded in the OM and calls `deserialize` to restore the binary. On the V1 static path, model loading calls Python `execute` once to record the task. Each of the two subsequent `acl.mdl.execute` calls replays the recorded task.

Step 4 deliberately omits the Python plugin directory: the binary used at run time must come from the OM, not from the source tree. On success the terminal ends with:

```text
PY_EAGER_OFFLINE_OM=PASS
PASS: 2 cases (first run, second run)
[INFO] Python eager-compilable Add offline sample PASS (compile+serialize with pyatc, deserialize+execute in pyacl process)
```

The script checks that the ATC log contains `PY_EAGER_COMPILE_DONE=1` and `PY_EAGER_SERIALIZE_DONE=1` and **no** launch marker (nothing should execute during compilation), and that the run log contains `PY_EAGER_DESERIALIZE_DONE=1` exactly once, with **no** compile marker (the binary must come from the OM and must not be recompiled). The script reports the `execute` callback count for reference. The OM is generated for `Ascend910B1` by default; set `SOC_VERSION` first for other chips.

## Code walkthrough

1. The [operator prototype](proto/add_custom.h) defines inputs `x`/`y`, output `z`, and dtypes through `REG_OP`. It is the OPP deliverable loaded by GE and the input to `gen_esb` for the ES graph-building API.
2. The [Python implementation](src/ge/eager_compilable_add.py) declares `infer_meta` with `@register_op` (both inputs must be ND `[8192]` float32; the output descriptor is inferred) and registers with `@register_op_impl`: `compile` (invokes BiSheng on `kernel/add_custom.asc`, cached by a hash of source and target platform), `execute` (validates inputs, allocates the output with `malloc_output_tensor`, launches through pyACL `binary_load_from_data` → `binary_get_function` → `launch_kernel_with_host_args`), and the paired `serialize`/`deserialize` (the framework rejects an unpaired declaration at registration time).
3. The [Ascend C kernel](kernel/add_custom.asc) always launches 8 blocks of 1024 elements each, entry name `add_custom`.
4. The [online script](run_online.sh) builds the OPP proto library and ES wrapper, adds both the OPP root and the Python plugin directory to `ASCEND_CUSTOM_OPP_PATH`, and runs the [Session self-check](src/run.py).
5. The [offline script](run_offline.sh) builds the deliverables, exports the AIR with [build_graph.py](src/build_graph.py), and loads the OM with [run_model.py](src/run_model.py) in a separate process after ATC generates it.

## Results and scope

| Case | Criteria |
|---|---|
| Online: first run, second run | The same graph runs two data sets in a row; output count, shape, dtype, format, and all 8192 elements are checked; `compile` exactly once (the `execute` count varies with the execution path and is reported for reference). |
| Online: reject wrong length, reject wrong dtype | One input has a wrong length or dtype and is rejected by `infer_meta` during graph building of the first `run_graph`; the kernel is never launched. |
| Offline: pyatc stage | The log contains the `compile` and `serialize` markers and no `execute` marker. |
| Offline: separate pyACL process | `deserialize` runs exactly once. On the V1 static path, `execute` records the task at load time, and each model execution replays the task. The script checks all 8192 outputs and verifies that the `compile` marker is absent. |

This sample uses a fixed length, dtype, and layout and targets GE integration learning. It shares the same mathematical contract and kernel constraints as the C++ sample (no broadcasting, arbitrary length, tail blocks, multiple dtypes, non-ND, or empty inputs). The file cache key of `compile` includes the source, header path, SoC, and NPU architecture; any change triggers recompilation.

## Layout

```text
python
├── CMakeLists.txt                        # OPP proto, ES wrapper
├── run_online.sh                         # online Session compile and execute (four self-checks)
├── run_offline.sh                        # AIR -> pyatc -> OM -> separate pyacl process
├── kernel/add_custom.asc                 # Ascend C source used by the compile callback
├── proto/add_custom.h                    # REG_OP prototype
├── proto/add_custom.cc                   # gen_esb input (prototype header only)
├── python/es_custom/__init__.py          # package entry template for the generated ES package
├── src/ge/eager_compilable_add.py # register_op(infer_meta) + register_op_impl(compile/execute/serialize/deserialize)
├── src/run.py                            # online Session graph and four self-checks
├── src/build_graph.py                    # offline ES graph export to AIR
└── src/run_model.py                      # separate pyacl process loads the OM and verifies
```
