# Eager Custom Operator Attached Stream Request and Resource Declaration End-to-End Sample

This sample builds one graph with `EagerAttachedStreamAddOp`. The operator declares `eager_aux` in `ResourceUsageReporter::DeclareResourceUsage`, then requests that key in `Execute` and launches the Add kernel on the framework-managed stream. See the [Python entry](python/README_en.md) for the attached-stream request.

## Sample Overview

- Graph construction entry: `GE`
- Operator programming language: `Ascend C` (RTC runtime compilation)

## Execution Flow

1. `Session::CompileGraph` invokes `DeclareResourceUsage` to report `eager_aux`.
2. The runner gets the compiled graph summary with `Session::GetCompiledGraphSummary`, reads the total stream count (including the declared attached stream) with `GetStreamNum`, and asserts that it equals the expected value 3: 2 logic streams assigned by the stream allocator for this graph plus 1 reported attached stream key (observed on Ascend 910B3 / CANN 9.3.0). A mismatch fails the sample.
3. `Session::LoadGraph` invokes `Execute` to request `eager_aux`, synchronize the main and attached streams with events, and launch the kernel on the attached stream.
4. `Session::ExecuteGraphWithStreamAsync` replays the graph twice with different inputs and checks every output element against `z = x + y`.

Each node gets a fresh event pair when its tasks are recorded at load time. Both replays run the recorded synchronization tasks. The runner destroys the events after unloading the graph and closing the session.

## Prerequisites

- CANN Toolkit with the Ascend C RTC toolchain, a matching driver, and an available NPU.
- CMake 3.14 or later and a C++17 compiler.

## Quick Start

```bash
source ${ASCEND_HOME_PATH}/set_env.sh
bash run.sh
```

On success, the output includes the following lines.

```text
[INFO] [ResourceUsage] DeclareResourceUsage reported key: eager_aux
[INFO] [StreamNum] GetStreamNum=3 expected=3 (2 logic streams + 1 reported attached stream key)
[INFO] [AttachedStream] kernel launched on attached stream 0x..., blocks=8
[INFO] [round 1] precision check passed (8192 elements)
[INFO] [round 2] precision check passed (8192 elements)
[INFO] ========== Eager AttachedStream + ResourceUsage Online E2E: ALL PASS ==========
```

`run.sh` also checks the log for `GetStreamNum=3 expected=3`; the runner exits with a non-zero code when the stream count does not match.

Use `DEVICE_ID` to select a device.

## Key Files

| File | Description |
|------|-------------|
| `ge/custom_op.cpp` | Implements resource declaration, attached-stream requests, and kernel launch. |
| `ge/add_custom.h` | Registers the operator prototype (`REG_OP`). |
| `session_run/main.cc` | Builds one graph, checks both replay rounds, and asserts that the compiled graph stream count equals the expected value. |
| `python/` | Python entry for the attached-stream request part (`request_attached_stream` + pyACL events), see the [Python README](python/README_en.md) |
| `add_custom_kernel/add_custom.asc` | Ascend C Add kernel source |
| `ge/utils/rtc_kernel_loader.cpp` | RTC compiles and loads the kernel |

## Operator Specification

| Item | Content |
|------|---------|
| Operator type | `EagerAttachedStreamAddOp` |
| Inputs | `x`, `y` |
| Output | `z` |
| Shape | `[8192]` float32 |
| Kernel | `add_custom` (RTC-compiled, block 1024) |
| Attached-stream key | `"eager_aux"` |
