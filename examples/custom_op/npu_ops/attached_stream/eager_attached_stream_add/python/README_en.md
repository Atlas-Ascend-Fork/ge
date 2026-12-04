# Python Runtime Attached-Stream Add Sample

## Overview

- Graph entry: `GE Python` (GraphBuilder + Python Session)
- Operator languages: `Ascend C` (prebuilt launcher) + `Python` (prototype inference and execution callback)
- Build: `REG_OP proto library, gen_esb ES wrapper, and launcher are built separately` (kernel source shared with the [getting-started sample](../../../basic_examples/getting_started_add/kernel/add.asc))
- Core pipeline: `execute callback → request_attached_stream → pyACL event synchronization between main and attached stream → launcher launches the kernel on the attached stream`
- Difference from other samples: the Python counterpart of the [C++ entry](../README_en.md) in this directory. C++ uses `EagerOpExecutionContext::RequestAttachedStream` + `aclrtCreateEventWithFlag`; Python uses `get_execute_ctx().request_attached_stream` + `acl.rt.create_event_with_flag`, with the same synchronization order line by line. Compared with the getting-started sample's `execute`, what this sample adds is "move the launch from the main stream to an attached stream and use events so the main stream consumes the output only after the kernel finishes".

The operator takes two contiguous ND float32 tensors of shape `[8192]` and computes `z[i] = x[i] + y[i]`, sharing the same mathematical contract and kernel as the getting-started sample.

[中文](README.md)

## When to use

- Learn runtime attached streams in Python: request a framework-managed physical attached stream by key inside `execute` and run the kernel on it.
- Understand main/attached stream synchronization: the attached stream starts concurrently with the main stream, so the operator must enforce ordering with events.
- Compare the same mechanism in both languages against the [C++ attached-stream sample](../README_en.md).

## Prerequisites

### CANN

- A correctly installed and configured CANN environment, for example after `source ${ASCEND_HOME_PATH}/set_env.sh`.
- Headers and libraries for `ACL`, `GE`, `Graph`, and `Ascend C`, with GE Python custom operator support (`register_op`, `register_op_impl`, Eager `execute`, `request_attached_stream`), `gen_esb`, and the ASC CMake toolchain.
- See the [installation guide](../../../../../../docs/en/quick_install.md) for toolkit and ops package installation.
- The run-time `execute` callback depends on the event interfaces of the `acl` Python package (pyACL) shipped with CANN.

### Frameworks and plugins

- This sample does not depend on PyTorch, TorchAir, TensorFlow, or PyPTO.

### Environment variables

- `ASCEND_HOME_PATH`
- `DEVICE_ID` (optional, default `0`), `ASCENDC_NPU_ARCH` (optional, default `dav-2201`)
- `ASCEND_CUSTOM_OPP_PATH` gets the OPP root and the Python plugin directory appended by `run.sh`
- `PYTHON_ATTACHED_STREAM_ADD_LAUNCHER` is set by `run.sh` to the launcher shared library path

### Additional requirements

- Linux, an Ascend device, and the matching driver
- `cmake` (>= 3.16), a C++17 `g++`, Python 3

## Quick start

Run from `examples/custom_op/npu_ops/attached_stream/eager_attached_stream_add/python`:

```bash
source ${ASCEND_HOME_PATH}/set_env.sh
bash run.sh
```

On success it prints `PASS: 2 cases (first run, second run)` and exits 0; build, execution, or verification failure exits 1; confirmed missing prerequisites exit 2. The log is saved to `build/online_python.log`.

## Code walkthrough

1. The [operator prototype](proto/add_custom.h) defines inputs `x`/`y` and output `z` through `REG_OP`. It is the OPP deliverable loaded by GE and the input to `gen_esb` for the ES graph-building API.
2. The [Python implementation](src/ge/attached_stream_add.py) declares `infer_meta` with `@register_op` and registers `execute` with `@register_op_impl`: validate inputs, allocate the output with `malloc_output_tensor`, request the attached stream with `request_attached_stream("eager_aux", 0)`, synchronize main and attached streams in the same order as C++, then call the launcher to launch the kernel on the attached stream.
3. The [Ascend C kernel and launcher](../../../basic_examples/getting_started_add/kernel/add.asc) are shared with the getting-started sample and export `LaunchGettingStartedAdd(x, y, z, stream)`; this sample passes the attached stream as `stream`, so the same launcher launches on the attached stream.
4. The [run script](run.sh) builds the OPP proto library, ES wrapper, and launcher, then runs the [Session self-check](src/run.py) and verifies log evidence.

## Main/attached stream synchronization order

The input and output shapes are fixed at `[8192]`, and GE selects the execution path using its defaults. With static task sinking, `execute` records the tasks below during model loading, and both `Session.run_graph()` calls replay them. The runner releases the events after unloading the graph and closing the session.

```text
main:      [input copy (Identity)] → record(ev_in)  → wait(ev_out) → reset(ev_out) → [output copy]
attached:  wait(ev_in) → reset(ev_in) → add kernel → record(ev_out)
```

- `record(ev_in, main)` → `stream_wait_event(attached, ev_in)`: the kernel runs after the input copy completes.
- `record(ev_out, attached)` → `stream_wait_event(main, ev_out)`: the output copy runs after the kernel completes.
- Each `reset` is queued after `wait` on the same waiting stream.
- The sample uses the same event flags as the C++ entry, `ACL_EVENT_SYNC | ACL_EVENT_CAPTURE_STREAM_PROGRESS | ACL_EVENT_TIME_LINE` (`0xB`), using the values from `acl_rt.h`.

## Results and scope

| Case | Criteria |
|---|---|
| First run, second run | The same graph runs two data sets in a row; output count, shape, and all 8192 elements are checked. |
| Attached-stream launch evidence | At least one line of `PYTHON_ATTACHED_STREAM_EXECUTE_LAUNCHED=1 key=eager_aux main=<main> aux=<attached>` in the log, with distinct `aux` and `main` handles on every line. |

This sample uses a fixed length, dtype, and layout and targets GE integration learning; it shares the same mathematical contract and kernel constraints as the getting-started sample. Interface semantics such as same-key reuse and different-key isolation are covered by unit tests (`tests/ge/ut/ge/graph/pyge_tests/python_custom_op_test.py`). For declaring the attached-stream count at compile time, see `EagerAttachedStreamAddOp` in the C++ entry of this directory.

## Layout

```text
eager_attached_stream_add/python
├── CMakeLists.txt                        # OPP proto, ES wrapper, prebuilt Add launcher (source ../../../basic_examples/getting_started_add/kernel/add.asc)
├── run.sh                                # build and run the two self-checks (two runs of the same graph)
├── proto/add_custom.h                    # REG_OP prototype
├── proto/add_custom.cc                   # gen_esb input (prototype header only)
├── python/es_custom/__init__.py          # package entry template for the generated ES package
├── src/attached_stream_events.py        # event creation and cleanup shared by the operator and runner
├── src/ge/attached_stream_add.py  # register_op(infer_meta) + register_op_impl(execute with attached-stream request and event sync)
└── src/run.py                            # online Session graph and two self-checks
```
