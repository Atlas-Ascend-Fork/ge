# Custom Operator Graph Integration Samples

[中文](./README.md)

## Start Here

| Start with C++ | Start with Python |
| --- | --- |
| [Native GE Add (C++)](./npu_ops/basic_examples/getting_started_add/cpp/README_en.md) · `bash run.sh` | [Native GE Add (Python)](./npu_ops/basic_examples/getting_started_add/python/README_en.md) · `bash run.sh` · still needs the C++ toolchain to build the REG_OP prototype |

Choose C++ or Python to learn how to integrate a language-independent custom operator, then run the command from the corresponding sample directory. Both entries use GE Session to run a prebuilt Ascend C kernel on two contiguous `[8192]` FP32 ND inputs and compute `z[i] = x[i] + y[i]`. The self-check verifies all 8192 output elements on each of two runs of the same graph and confirms that an incorrect length or dtype is rejected before kernel launch.

> **Toolchain note for the Python entry**: the operator prototype (`REG_OP`) and the ES graph-building wrapper of the current Python entry are still built by the C++ toolchain (`gen_esb` generates the ES API from the prototype library), so the Python entry also requires `cmake` and a C++17-capable `g++`. A pure-Python flow (prototype and ES API generation without compilation) is a later-stage goal.

After the introductory sample, explore online kernel compilation, offline serialization and recovery of compiled artifacts, address refresh, and attached streams. The two [shape inference samples](#shape-inference) show how to determine the output shape. For computation on the host, start with the [Host CPU operator samples](#host-cpu-operator-samples).

## NPU Operator Samples

### Basic Examples

| Learning goal | Prerequisite | Entry and what to observe |
| --- | --- | --- |
| First Add: registration, inference, and execution | None | [`getting_started_add`](./npu_ops/basic_examples/getting_started_add/README_en.md): choose C++ or Python above and follow the prebuilt kernel launch. |
| Online kernel compilation | Getting started | Imperative (`compile` produces a binary and `execute` consumes it): [C++](./npu_ops/basic_examples/compilable_portable_add/cpp/README_en.md#online-session-compilation-and-execution-read-first) (`bash run_online.sh`) uses RTC; [Python](./npu_ops/basic_examples/compilable_portable_add/python/README_en.md#online-session-compilation-and-execution-read-first) (`bash run_online.sh`) uses BiSheng and maps one-to-one to the C++ callbacks. Declarative (`compile` followed by `declare_launch_args` handing the launch to GE): [Python: `annotated_args_refresh_add`](./npu_ops/address_refresh/annotated_args_refresh_add/online/python/README_en.md) (`bash run.sh`). See each README for its input contract. |
| Offline serialization and recovery of compiled artifacts | Online kernel compilation | [C++](./npu_ops/basic_examples/compilable_portable_add/cpp/README_en.md#offline-om-serialization-and-recovery) (`bash run.sh`): `Serialize` saves the compiled binary in the offline OM. When a separate ACL process loads the OM, `Deserialize` restores the binary for kernel launch. [Python](./npu_ops/basic_examples/compilable_portable_add/python/README_en.md#offline-om-serialization-and-recovery) (`bash run_offline.sh`): `serialize`/`deserialize` map one-to-one to the C++ callbacks and restore across processes on the same pipeline. |

### Address Refresh and Task Launch

| Learning goal | Prerequisite | Entry and what to observe |
| --- | --- | --- |
| Callback-based refresh | Getting started | [`args_refresh_add_custom`](./npu_ops/address_refresh/args_refresh_add_custom/cpp/README_en.md) (C++ only): `MallocReadOnlyDevArgs` allocates arguments and `ArgsUpdater::UpdateHostArgs` updates addresses. Compare execution with and without address refresh. |
| Online declarative refresh | Online compilation Add | [`annotated_args_refresh_add` online](./npu_ops/address_refresh/annotated_args_refresh_add/README_en.md): [C++](./npu_ops/address_refresh/annotated_args_refresh_add/online/cpp/README_en.md) / [Python](./npu_ops/address_refresh/annotated_args_refresh_add/online/python/README_en.md) declares I/O address slots; GE generates tasks and refreshes addresses. |
| Offline declarative delivery | Online declarative refresh | [`annotated_args_refresh_add` offline](./npu_ops/address_refresh/annotated_args_refresh_add/README_en.md): GE saves the declared launch data in the OM for [C++](./npu_ops/address_refresh/annotated_args_refresh_add/offline/cpp/README_en.md) / [Python](./npu_ops/address_refresh/annotated_args_refresh_add/offline/python/README_en.md). For static-shape operators that use declarative address refresh, GE can save the launch data in the OM and enable offline delivery without custom serialization or deserialization. |

### Requesting Attached Streams

| Learning goal | Prerequisite | Entry and what to observe |
| --- | --- | --- |
| Declare and request attached streams | Getting-started Add | The [C++](./npu_ops/attached_stream/eager_attached_stream_add/README_en.md) and [Python](./npu_ops/attached_stream/eager_attached_stream_add/python/README_en.md) samples request an attached stream, synchronize it with the main stream using events, and launch the kernel on it. The C++ sample also reports the same key at compile time with `DeclareResourceUsage` and queries the total stream count with `GetStreamNum`. |

### Shape Inference

| Learning goal | Prerequisite | Entry and what to observe |
| --- | --- | --- |
| Read the axis value and re-infer the shape before execution | Getting-started Add | [`value_dependent_shape_concat_v2`](./npu_ops/shape_inference/value_dependent_shape_concat_v2/README_en.md) (C++ only, `bash run.sh`): change the runtime axis on the same graph and check negative and invalid axes. |
| Write back the actual shape after execution | Getting-started Add | [`data_dependent_shape_where_like`](./npu_ops/shape_inference/data_dependent_shape_where_like/README_en.md) (C++ only, `bash run.sh`): WhereLike allocates by the upper bound and writes back the shape and actual byte count after computation. |

## Host CPU Operator Samples

| Learning goal | Prerequisite | Entry and what to observe |
| --- | --- | --- |
| Host CPU operator | None | [`host_cpu_add`](./host_cpu_ops/host_cpu_add/README_en.md) has [C++](./host_cpu_ops/host_cpu_add/cpp/README_en.md) / [Python](./host_cpu_ops/host_cpu_add/python/README_en.md) entries: the same dual-backend `AddCustom` verifies compile-time constant folding, runtime Host scheduling, and Device execution in turn, so you can observe when the Host callback fires and what it computes under each trigger. |

## Kernel Stacks

| Learning goal | Prerequisite | Entry and what to observe |
| --- | --- | --- |
| Integrate a PyPTO operator with GE | Python getting-started Add | [`pypto_add`](./kernel_stacks/pypto_add/README_en.md): call a JIT-compiled PyPTO kernel from a GE Python execution callback. |
| Integrate a Triton operator with GE | Getting-started Add | [`triton_add`](./kernel_stacks/triton_add/README_en.md) (`bash ge/run_session.sh`): the GE deliverable loads the prebuilt npubin and a Session builds and runs the graph directly, without TensorFlow. |
| Integrate a TileLang operator with GE | Getting-started Add | [`tilelang_add`](./kernel_stacks/tilelang_add/README_en.md): the C++ `Compile` callback invokes the Python compiler to build the `.so` online, and `Execute` loads and runs it. |

## Frontend Integration

| Learning goal | Prerequisite | Entry and what to observe |
| --- | --- | --- |
| Map a PyTorch node to GE Add | Getting-started Add | [`torchair_ascendc_add`](./frontend_integration/torchair_ascendc_add/README_en.md): use a TorchAir converter to integrate Ascend C Add and compare eager and graph modes. The inputs are two contiguous FP16 ND `[8, 2048]` tensors on the same device. |
| Call Triton Add through TensorFlow | Getting-started Add (optional) | [`tensorflow_triton_add`](./frontend_integration/tensorflow_triton_add/README_en.md): register and integrate the operator through TensorFlow; GE loads the npubin and launches the Triton kernel. The native sample is not required. |

## General Development Process

### 1. Write Custom Operator Deliverables

Custom operator deliverables are usually a `.so` that can be loaded by GE / framework plugins, the core is implementing capability interfaces in `inc/graph_metadef/external/graph/custom_op.h`, and registering through `REG_AUTO_MAPPING_OP`. GE native graph composition scenarios also need to provide `REG_OP` proto header file, describing operator's inputs, outputs and attributes, for use when creating op type on graph composition side.

Currently provided interface functionality:

| Interface / Macro | Purpose |
|------------------|---------|
| `class BaseCustomOp` | Common base class for custom operator capability interfaces, user implementation classes combine and inherit other capability interfaces as needed. |
| `class EagerExecuteOp` | Runtime execution capability, can get input Tensor, allocate output Tensor, allocate workspace and initiate kernel call. |
| `class HostCpuExecuteOp` | Host-side execution capability, can get input Tensor, allocate output Tensor, and compute during constant folding or Host CPU runtime. |
| `class ArgsUpdater` | Callback-based args address refresh capability. When I/O addresses change, GE invokes `UpdateHostArgs` to update the existing args buffer. |
| `class AnnotatedArgsOp` | Declarative kernel launch and args layout capability. At compile time, `DeclareLaunchArgs` annotates input, output, and workspace address slots so GE can generate tasks and refresh addresses. |
| `class ShapeInferOp` | Shape / DataType derivation capability, used to set output description during compilation or graph composition phase. |
| `class CompilableOp` | Online compilation capability, suitable for reading input metadata, compiling kernel or preparing compilation products during GE/ATC compilation process. |
| `class PortableOp` | Serialization / deserialization capability, used to serialize / deserialize custom operator kernel bin during OM save and load phases. |
| `REG_OP` | Define GE native graph composition visible operator proto, usually copied to `op_graph/include/` with deliverables. |
| `REG_AUTO_MAPPING_OP` | Static registration of custom operator type and creation macro, GE creates corresponding implementation class by operator type. |

Interface combination selection by scenario:

| Scenario | Recommended Implementation |
|---------|----------------------------|
| HostCpu constant folding | `HostCpuExecuteOp` + `ShapeInferOp(optional)` |
| Dynamic graph online execution | `EagerExecuteOp` + `ShapeInferOp(optional)` |
| Dynamic graph online execution + operator online compilation | `EagerExecuteOp` + `CompilableOp` + `ShapeInferOp(optional)` |
| Offline OM execution with operator-managed serialization | `EagerExecuteOp` + `CompilableOp` + `ShapeInferOp(optional)` + `PortableOp` |
| Callback-based address refresh + online execution | `EagerExecuteOp` + `ArgsUpdater` + `ShapeInferOp(optional)` |
| Declarative address refresh + online execution + operator online compilation | `CompilableOp` + `AnnotatedArgsOp` + `ShapeInferOp(optional)` |
| Declarative address refresh + offline OM + operator online compilation | `CompilableOp` + `AnnotatedArgsOp` + `ShapeInferOp(optional)` |

Deliverable naming can be chosen according to samples, but need to ensure operator type, registration class name and graph composition side used op type are aligned. Source file names carry no language prefix (the language is expressed by the `cpp/` / `python/` directory); when one operator has both a C++ and a Python implementation, distinguish them by the op type prefix, for example C++ `GettingStartedAddCustom` versus Python `PythonGettingStartedAdd`.

### 2. Configure Deliverable Path

Custom operator deliverables need to be exposed to GE / ATC / framework plugins through `ASCEND_CUSTOM_OPP_PATH`. Recommend organizing by OPP package root directory:

```text
<custom_opp_root>/
├── op_graph
│   ├── include
│   │   └── xxx_custom.h
│   └── lib
│       └── <os>
│           └── <arch>
│               └── libxxx_custom_op.so
└── framework
    └── tensorflow
        └── npu_supported_ops.json  // Needed when Tensorflow enters graph
```

GE graph composition configuration method:

```bash
export ASCEND_CUSTOM_OPP_PATH="<custom_opp_root>:$ASCEND_CUSTOM_OPP_PATH"
```

`<os>/<arch>` select by running environment, for example `linux/x86_64`, `linux/aarch64`. When offline saving OM, if model needs to carry custom operator so, GE will read `.so` deliverables under `<custom_opp_root>/op_graph/lib/<os>/<arch>/` based on running environment.

Samples place their OPP deliverables under `output/` in each entry directory. The `compilable_portable_add` Python entry uses `output/online/` and `output/offline/` to keep libraries with the same name from overwriting each other. When setting `ASCEND_CUSTOM_OPP_PATH` manually, point it at the corresponding OPP root. For Python samples, also configure the plugin directory as described in the sample README.

### 3. Graph Composition and Frontend Integration

When GE native graph composition, graph composition side needs to see `REG_OP` proto header file, and create op type consistent with `REG_AUTO_MAPPING_OP` registration name in graph. Refer to `compilable_portable_add` and `data_dependent_shape_where_like`.

When PyTorch / TorchAir enters graph, besides GE side custom operator `.so`, also need Python / PyTorch side registration and conversion logic:

| Frontend | Additional Deliverables / Configuration |
| --- | --- |
| PyTorch + TorchAir | Need `TORCH_LIBRARY` / `TORCH_LIBRARY_IMPL` to register Python visible operators, and convert PyTorch nodes to GE custom operators through TorchAir converter. |
| TensorFlow | Need TensorFlow side custom operator `.so`, and provide `npu_supported_ops.json` recognizable by framework plugin; TensorFlow Adapter handles graph composition and will bring in GE side `REG_OP` information. |

Different frontends have different "enter graph" responsibilities, but ultimately need to let op type in GE graph map to custom operator implementation class.

### 4. Compile and Run

Common run methods:

| Method | Description | Interface Requirements |
| --- |---------| --- |
| Online / Direct execution | Execute directly after in-process graph composition, or execute during framework graph mode runtime. | Usually need `EagerExecuteOp`, and implement `ShapeInferOp` as needed. |
| Offline OM | Generate offline OM model through ATC after graph composition, then load and execute by ACL. | Choose how to persist operator state and kernel launch data. |

Offline delivery has three parts:

- **Implementation library:** GE can package the custom operator implementation library with the OM.
- **Operator-managed data:** `PortableOp` lets the operator serialize and restore its own data, such as a compiled kernel binary.
- **Declarative kernel launch data:** With `AnnotatedArgsOp`, the operator passes kernel launch data to GE through `DeclareLaunchArgs`. GE can preserve the data in the OM and launch the task at runtime.

The declarative path can produce an OM without `PortableOp`. If neither mechanism persists data needed at runtime, the operator must supply that data separately.

### 5. Development Checklist

- Operator type name, registration class name, graph composition side op type remain consistent.
- Kernel bin, source code origin clear, path does not depend on temporary working directory.
- `ASCEND_CUSTOM_OPP_PATH` points to OPP package root directory, not arbitrarily pointing to some `.so` directory, unless corresponding sample explicitly adopts simplified directory.
- TensorFlow / PyTorch enter graph scenarios simultaneously check whether framework side deliverables and GE side deliverables are both loaded.
