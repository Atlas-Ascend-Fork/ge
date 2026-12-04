# Getting Started with GE Native Custom Add

## Sample Overview

- Graph construction entry: `GE` (in-process C++ graph building + `Session::RunGraph`)
- Operator programming language: `Ascend C`
- Compilation method: `.asc` and `.cpp` compiled in same target (kernel source at topic-level `../kernel/add.asc`, shared with the Python entry)
- Model sinking capability: `Not applicable`
- Core pipeline: `Ascend C kernel and host-side custom op compiled in same library -> GE deliverables -> In-process graph construction -> Session::RunGraph`
- Difference from other samples: This is the first GE lesson: a fixed-shape Add walks through the minimal loop of "registration - shape/dtype inference - execution - verification", sharing the same kernel source and math contract with the [Python counterpart](../python/README_en.md); the output shape does not depend on input values, and online compilation / model sinking are not involved.

This sample runs `GettingStartedAddCustom` through a GE Session. It takes two contiguous ND float32 tensors of shape `[8192]` and computes `z[i] = x[i] + y[i]`. The Ascend C kernel ([../kernel/add.asc](../kernel/add.asc)) is compiled during the build and its source is shared with the [Python counterpart](../python/README_en.md).

[中文](README.md)

## Applicable Scenarios

- Learn GE native custom operator development at minimal cost: `REG_OP` prototype, `REG_AUTO_MAPPING_OP` registration, `ShapeInferOp` inference and `EagerExecuteOp` execution.
- Understand the full flow of in-process graph building in a GE Session, running `RunGraph` and verifying outputs.
- Study the same operator through a C++/Python bilingual comparison.

## Prerequisites

### CANN

- CANN environment has been correctly installed and configured, e.g., executed `source ${ASCEND_HOME_PATH}/set_env.sh`.
- Current environment has `ACL`, `GE`, `Graph`, `Ascend C` related headers and libraries, supporting `ShapeInferOp`, `EagerExecuteOp` and the ASC CMake toolchain.
- Follow [installation guide](../../../../../../docs/en/quick_install.md) to complete toolkit and ops package installation.

### Framework and Plugins

- This sample does not depend on PyTorch, TensorFlow or TorchAir.

### Environment Variables

- `ASCEND_HOME_PATH`
- `DEVICE_ID` (optional, defaults to `0`), `ASCENDC_NPU_ARCH` (optional, defaults to `dav-2201`, override per product)
- `ASCEND_CUSTOM_OPP_PATH` will be automatically appended as current sample's `output/` in `run.sh`

### Additional Dependencies

- Linux, an Ascend device and matching driver
- `cmake` (>= 3.16), a C++17-capable `g++`

## Quick Run

In the `examples/custom_op/npu_ops/basic_examples/getting_started_add/cpp` directory, run:

```bash
source ${ASCEND_HOME_PATH}/set_env.sh
bash run.sh
```

On success it prints `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` and exits 0; build, execution or verification failure exits 1, and a confirmed missing prerequisite exits 2.

## Code path

1. The [operator definition](ge/getting_started_add.h) declares inputs, output, and data types with `REG_OP`.
2. The [implementation](ge/custom_op.cpp) registers the operator with `REG_AUTO_MAPPING_OP`. GE calls `ShapeInferOp` to infer the output shape and data type. It calls `EagerExecuteOp` at runtime to allocate the output and launch the kernel on the framework stream.
3. The [Ascend C kernel](../kernel/add.asc) is compiled into the delivery library by CMake. It uses the Add computation from the [RTC sample](../../compilable_portable_add/cpp/ge/add_custom_kernel.cpp) and launches eight blocks of 1,024 elements each.
4. The [run script](run.sh) installs the implementation under `output/op_graph/lib/linux/<arch>/` and the operator header under `output/op_graph/include/`, then adds `output/` to `ASCEND_CUSTOM_OPP_PATH` for the sample process. The [Session program](session_run/main.cc) builds `Data + Data → GettingStartedAddCustom` and runs the checks.

## Results and scope

| Case | Check |
|---|---|
| First run, second run | Run the same graph with two sets of data. Check the output count, shape, data type, format, byte size, and all 8,192 elements. |
| Reject wrong length, reject wrong dtype | Give one input an invalid length or data type and verify rejection during graph addition or compilation. |

Note: both negative cases are rejected at the inference stage and never reach `Execute`. The `IsExpectedInput` validation inside `Execute` is a second line of defense aligned with the Python entry, and the negative cases of this sample do not cover that branch.

The program prints `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` and exits with status 0 after all checks pass. Status 1 indicates a build, execution, or verification failure. Status 2 indicates a confirmed missing prerequisite. The sample uses a fixed length, data type, and layout to illustrate GE integration. See the [value-dependent shape](../../../shape_inference/value_dependent_shape_concat_v2/README_en.md), [data-dependent shape](../../../shape_inference/data_dependent_shape_where_like/README_en.md), and [compilation and OM delivery](../../compilable_portable_add/README_en.md) samples for related paths.
