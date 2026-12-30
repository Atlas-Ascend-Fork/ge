# Kernel Compilation and Offline Serialization for an Ascend C Custom Add

## Overview

The sample demonstrates two capabilities of the same GE custom Add operator. During graph compilation, `CompilableOp::Compile` reads the Ascend C source, calls `aclrtc` to compile the kernel, and stores one binary. During graph execution, `EagerExecuteOp::Execute` retrieves the binary and launches the kernel. RTC is the kernel compilation tool used during graph compilation.

The offline entry builds on that compilation path with `PortableOp`. ATC calls the same `Compile` implementation, model saving calls `Serialize` to write the operator's compiled artifacts into the OM, and a separate ACL process calls `Deserialize` when loading the OM. `Execute` then uses the restored binary. The two entries share the operator implementation, and each builds and compiles its own graph.

## When to Use Each Entry

1. **Start with kernel compilation and online execution.** Run `bash run_online.sh`. Follow `Compile → Execute` during the first `RunGraph` to see how execution retrieves the binary produced during graph compilation. This step uses GE Session.
2. **Continue with offline serialization and recovery.** Run `bash run.sh`. Follow `Serialize → OM → Deserialize` on top of the same kernel compilation mechanism to see how AIR, ATC, and ACL deliver the binary to a separate process.

## Prerequisites

### CANN

- CANN environment has been correctly installed and configured, e.g., executed `source ${ASCEND_HOME_PATH}/set_env.sh`.
- Current environment has `ACL`, `GE`, `Graph` related headers and libraries.
- Follow [installation guide](../../../../../../docs/en/quick_install.md) to complete toolkit and ops package installation.

### Framework and Plugins

- This sample does not depend on PyTorch or TensorFlow.

### Environment Variables

- `ASCEND_HOME_PATH`
- `ASCEND_CUSTOM_OPP_PATH` will be automatically appended with `output/` in `run.sh`, and custom operator deliverables will be placed in `output/op_graph/lib/linux/x86_64/` or `output/op_graph/lib/linux/aarch64/`

### Additional Dependencies

- `cmake`
- `g++`

## Quick Run

Execute in `examples/custom_op/npu_ops/basic_examples/compilable_portable_add/cpp` directory

### Online Session Compilation and Execution (read first)

```bash
bash run_online.sh
```

This entry builds and installs the custom operator delivery package, adds `output/` to `ASCEND_CUSTOM_OPP_PATH`, then uses GE Session to build a graph with the same contract as the [getting started Add sample](../../getting_started_add/README_en.md): two inputs, a single `AddCustom` node, all `[8192]`, `DT_FLOAT`, `FORMAT_ND`.

- The first `RunGraph` triggers the graph build, which calls `AddCustom::Compile`. The callback reads `ge/add_custom_kernel.cpp`, compiles the kernel via `aclrtc`, and stores the non-empty binary.
- The execution phase of `RunGraph` triggers `AddCustom::Execute`: it loads the stored binary directly and launches on the framework stream.
- The first run (`x[i]=i%17, y[i]=i%7`) and the second run (`x[i]=-(i%17)`) reuse the same graph and verify all 8192 outputs element by element.

On success the terminal finally prints:

```text
PASS: 2 cases (first run, second run)
[INFO] Online compile sample PASS: Compile produced the [8192] binary and Execute consumed it
```

The script also checks the mechanism evidence in the log: `aclrtcCompileProg succeeded`, a nonzero `binary data size`, a matching `binary loaded successfully` size, and successful launch with 8 blocks. Exit codes: 0 all passed, 1 build/execute/verify failure, 2 missing prerequisite environment. The run log is saved at `build_online/online_session.log`. The online entry uses its own `build_online/` directory, fully isolating its CMake cache from the offline `run.sh`'s `build/`; the two entries can run in any order, and the offline script explicitly enables the targets it needs, so no manual cache cleanup is required.


### Offline OM Serialization and Recovery

```bash
bash run.sh
```

The offline graph uses the same mathematical contract as the online graph: two contiguous `[8192]` FP32 ND inputs `x` and `y`, and one `AddCustom` node computing `z[i] = x[i] + y[i]`. Each input and output is 32768 bytes.

`run.sh` adds `output/` to `ASCEND_CUSTOM_OPP_PATH`, exports `output/single_add.air`, uses ATC to compile `output/single_add.om`, and starts a separate ACL process to load the OM. The default ATC target is `Ascend910B1`; on a 910B3 use `SOC_VERSION=Ascend910B3 bash run.sh`.

### Step-by-step Method

If you want to manually observe artifacts at each stage, you can execute:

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

Where `export ASCEND_CUSTOM_OPP_PATH="$(pwd)/output:$ASCEND_CUSTOM_OPP_PATH"` is used to add custom operator package root directory to environment variable, then GE/ATC will load deliverables according to `output/op_graph/lib/<os>/<arch>/libcust_opapi.so` rule.

## Directory Structure and Key Files

```text
cpp
├── CMakeLists.txt
├── README.md
├── run.sh
├── run_online.sh             // Online Session compile and execute entry
├── ge
│   ├── add_custom_kernel.cpp // Ascend C kernel source read during graph compilation
│   ├── add_custom.h          // AddCustom unique proto definition, shared by deliverables and graph construction side
│   ├── custom_op.cpp         // CompilableOp/PortableOp/ShapeInferOp main process implementation
│   └── utils
│       └── compile_utils.cpp // Compile-time input Tensor reading, platform info, and kernel path helpers
├── graph_build
│   └── main.cc               // Construct graph and export single_add.air
├── session_run
│   └── main.cc               // Online Session driver: first RunGraph triggers graph compilation producing the binary, execution consumes it (two same-graph runs)
└── model_exec
    └── main.cc               // Load om offline model and execute
```

Key files:

- `ge/custom_op.cpp` Implements kernel compilation during graph compilation, artifact serialization and recovery during OM save and load, output inference, and kernel launch.
- `ge/add_custom.h` `AddCustom` unique proto definition; graph construction side uses the same name header file generated to `output/op_graph/include/`.
- `ge/add_custom_kernel.cpp` Ascend C kernel source read during graph compilation phase.
- `ge/utils/compile_utils.cpp` Reads compile-time input tensors and platform information and locates the kernel source.
- `graph_build/main.cc` Build minimum Add graph and export `single_add.air`.
- `session_run/main.cc` Online Session driver: builds the getting-started-Add-contract two-input single-node Add graph; the graph build of the first `RunGraph` triggers RTC compilation to generate the binary, the execution phase `Execute` loads the stored binary directly, and verifies all outputs of both runs element by element.
- `model_exec/main.cc` Load the offline OM, check its input and output descriptors, and verify two runs of the same model element by element.
- `run.sh` Chain configure, build, install, ATC offline compilation and model execution.

## Callback Order

| Entry | Kernel compilation and use |
| --- | --- |
| GE Session | The first `RunGraph` calls `Compile` during graph compilation. `Execute` loads the stored binary. |
| ATC + ACL | After AIR export, ATC calls `Compile` during graph compilation. `Serialize` saves the binary in the OM, and `Deserialize` restores it when the ACL process loads the OM. `Execute` then launches the kernel. |

`Compile` and `Execute` check the fixed contract for both inputs. The operator writes the bytes of a single kernel binary into the OM.

## Build Artifacts

- `output/op_graph/lib/linux/x86_64/libcust_opapi.so` Custom operator deliverables used by GE/ATC offline compilation in Linux x86_64 environment; aarch64 environment corresponds to `output/op_graph/lib/linux/aarch64/libcust_opapi.so`.
  The build links the entire CANN `libcustom_op_registry_static.a` archive so the OM loader can resolve the operator creator entry points from this shared library.
- `output/op_graph/include/add_custom.h` AddCustom proto header file that can be directly used by graph construction side, generated by copying from `ge/add_custom.h` during build phase.
- `output/op_graph/lib/linux/x86_64/add_custom_kernel.cpp` Kernel source file output together with deliverables, read during graph compilation; aarch64 environment corresponds to `output/op_graph/lib/linux/aarch64/add_custom_kernel.cpp`.
- `output/single_add.air` AIR file exported by graph construction program, as ATC offline compilation input.
- `output/single_add.om` `.om` offline model file generated by ATC offline compilation.
- `build/compilable_add_graph_build` graph_build program.
- `build_online/compilable_add_session_run` Online Session self-check program (used by `run_online.sh`).
- `build/compilable_add_model_exec` om offline model execution program.

## Offline Result Verification

The ACL driver checks for two inputs and one output, each `[8192]`, FP32, ND and 32768 bytes. It then reuses the loaded model with the same two datasets as the online entry. Both use `y[i]=i%7`; `x[i]` is `i%17` in the first run and `-(i%17)` in the second. After each execution, the driver reads all 8192 outputs and compares each value against host-computed `x[i]+y[i]`. A failure at any step returns a nonzero status. Both runs must pass to see:

```text
first run: checked all 8192 output elements against host reference
second run: checked all 8192 output elements against host reference
PASS: 2 cases (first run, second run)
```

Check `output/single_add.air` and `output/single_add.om`, plus the `Input[0]`, `Input[1]` and `Output[0]` descriptor lines printed by the driver. In the ATC stage, look for `aclrtcCompileProg succeeded`, a nonzero `binary data size` and `Serialize completed`. In the ACL stage, look for `Deserialize completed`, `binary loaded successfully` and `kernel launched successfully with block_num: 8`. Keep the custom operator implementation library available when loading the model: the OM restores the compiled artifact, not the implementation library.

If failed, priority checks:

- Whether `ASCEND_HOME_PATH` has been set and CANN environment has been correctly `source`d.
- Whether `atc` is available.
- Whether `output/op_graph/lib/<os>/<arch>/libcust_opapi.so`, `output/op_graph/lib/<os>/<arch>/add_custom_kernel.cpp` and `output/op_graph/include/add_custom.h` have been generated.
- Whether current `soc_version` matches actual environment, `run.sh` defaults to `Ascend910B1`.
- If ATC reports `Initialize custom and builtin sub-information library failed`, check the preceding FE logs for the sub-library initialization error and verify that the corresponding CANN toolkit and ops package environment is loaded.

## Notes / Limitations

- `build/compilable_add_model_exec` needs to pass model path as positional parameter.
- `run.sh` will automatically append `ASCEND_CUSTOM_OPP_PATH` as `output/`, so that `ATC offline compilation` loads `libcust_opapi.so` according to `op_graph/lib/<os>/<arch>/` directory specification.
- The sample stores one binary. Its kernel is fixed to FP32 ND `[8192]`, with 8 blocks of 1024 elements. Broadcasting and other lengths, data types or formats are not supported.
- Current sample depends on installed CANN toolkit headers and directly reads compile-time input via `OpCompileContext::GetInputTensor`.

## Appendix

### Reference Documentation

- RTC tool reference: [Ascend C Operator JIT Compilation](https://www.hiascend.com/document/detail/zh/CANNCommunityEdition/900beta2/opdevg/Ascendcopdevg/atlas_ascendc_10_00040.html)
- ATC offline compilation reference: [ATC Tool Usage Guide](https://www.hiascend.com/document/detail/zh/CANNCommunityEdition/900beta2/devaids/atctool/atlasatc_16_0003.html)
