# Call Triton Add through TensorFlow

## Sample Overview

- Graph construction entry: `TensorFlow`
- Operator programming language: `Triton`
- Compilation method: `Pre-compiled to npubin`
- Model sinking capability: `Not applicable`
- Core pipeline: The TensorFlow Adapter adds `AddCustom` to the GE graph. The GE deliverable `libcust_opapi.so` loads the `npubin` and launches the Triton kernel.

This sample does not require the native sample. To verify the Triton kernel with GE Session alone, see the separate [native GE sample](../../kernel_stacks/triton_add/README_en.md).

## Applicable Scenarios

- Want to see custom operator graph integration example in `TensorFlow + Triton` scenario.
- Want to reference cooperation between `npubin`, TensorFlow deliverables, and GE deliverables.
- Want to verify numerical correctness of Triton kernel in TensorFlow graph.
- Not suitable for understanding `TorchAir` or `ATC offline compilation -> om offline model` pipeline.

## Prerequisites

### CANN

- CANN toolkit and ops packages installed and configured.
- `ASCEND_HOME_PATH` set.
- Follow [installation guide](../../../../docs/en/build.md#1-environment-preparation) to complete toolkit and ops package installation.

### Framework and Plugins

- Installed `Triton-Ascend`.
- Installed `TensorFlow 1.15` or `TensorFlow 2.6.5` and corresponding framework plugin packages.

References:

- [Triton-Ascend Installation Guide](https://gitcode.com/Ascend/triton-ascend/blob/main/docs/en/installation_guide.md)
- [Triton-Ascend Quick Start](https://gitcode.com/Ascend/triton-ascend/blob/main/docs/en/quick_start.md)
- [TensorFlow 1.15 Migration Guide](https://www.hiascend.com/document/detail/zh/TensorFlowCommunity/850/migration/tfmigr1/tfmigr1_000008.html)
- [TensorFlow 2.6.5 Migration Guide](https://www.hiascend.com/document/detail/zh/TensorFlowCommunity/850/migration/tfmigr2/tfmigr2_000007.html)

### Environment Variables

- `ASCEND_HOME_PATH`
- `ASCEND_CUSTOM_OPP_PATH`
- `TRITON_ADD_NPUBIN`: required. Path to the `add_kernel.npubin` generated this time; when unset, the operator falls back to `./add_kernel.npubin` in the working directory, which does not exist when the test script is started from `tensorflow/`.
- `TRITON_ADD_FFTS_ADDR`: required. Set to `1` or `0` according to the step-0 result; it decides whether the kernel args start with `ffts_addr`.
- `TRITON_CACHE_DIR`: recommended to point to a sample-dedicated directory so that the `npubin` generated this time is easy to locate and does not mix with the cache of other Triton samples.

### Additional Dependencies

- `python3`
- `g++`
- `cmake`

## Quick Run

Execute shortest path in `examples/custom_op/frontend_integration/tensorflow_triton_add` directory

### Step 0: Check Whether the npubin Enables FFTS Scheduling

Run the following script in the environment where the `npubin` is compiled (that is, the environment where `add_custom_kernel.py` runs successfully, with `torch`, `torch_npu` and Triton-Ascend importable), to check whether the `npubin` compiled by Triton depends on the FFTS scheduling feature:

```bash
python3 - <<'PY'
import torch  # noqa: F401
import torch_npu  # noqa: F401  # npu_utils.so links against libtorch_npu.so, load it first

from triton.backends.ascend.utils import is_ffts_supported, force_disable_ffts

try:
    # Prefer the real compilation target, same source as the triton-ascend launcher check
    from triton.backends.ascend.driver import NPUUtils
    arch = NPUUtils().get_arch()
except Exception as e:
    # Expose the real reason instead of silently falling back to the deprecated helper
    print("NPUUtils failed:", e)
    from triton.backends.ascend.utils import get_ascend_arch_from_env
    arch = get_ascend_arch_from_env()

if not arch:
    print("arch = <empty>: undetermined, do NOT treat it as False")
    raise SystemExit(1)

try:
    disabled = force_disable_ffts(arch)
except TypeError:
    # Compatible with the legacy argument-less signature
    disabled = force_disable_ffts()

print("arch =", arch)
print("need ffts_addr =", is_ffts_supported(arch) and not disabled)
PY
```

- `need ffts_addr = True`: the first kernel argument must be the C2C control region address (`ffts_addr`). Run `export TRITON_ADD_FFTS_ADDR=1` before starting TensorFlow. A mismatched layout can cause the launch or result checks to fail.
- `need ffts_addr = False`: run `export TRITON_ADD_FFTS_ADDR=0` before starting TensorFlow to omit `ffts_addr`.
- The script prints `arch = <empty>: undetermined, do NOT treat it as False` and exits with code `1`: the compilation target is unavailable in the current environment, which must **not** be treated as `False`. Confirm that `torch`, `torch_npu` and Triton-Ascend are correctly installed and that the NPU device is visible (`npu-smi info` works), then rerun the script in the same environment where the `npubin` was generated. If `NPUUtils failed: ...` was printed, use that exception message to locate the environment problem.

This check uses the same logic that triton-ascend applies when generating launchers and when deciding whether to disable FFTS while compiling the `npubin`: `is_ffts_supported(arch) and not force_disable_ffts(arch)`, where `arch` is the compilation target.

> **Note:**
>
> - The script must `import torch_npu` first: the `npu_utils.so` loaded by `NPUUtils()` links against `libtorch_npu.so`, so importing it raises `ImportError` otherwise. If that error were swallowed silently, the script would fall back to the deprecated helper and reach a wrong conclusion.
> - Do not rely on `get_ascend_arch_from_env()` alone for this check. Newer Triton-Ascend versions deprecated that helper (it only prints a warning and returns an empty string), which makes the check always print `False`. The signature of `force_disable_ffts` is either argument-less or takes `arch`, depending on the version; the script above handles both.

### Recommended Method

```bash
cd add_custom_kernel
export TRITON_CACHE_DIR="$(pwd)/triton_cache"   # sample-dedicated cache, so the npubin location is known
python3 add_custom_kernel.py
export TRITON_ADD_NPUBIN="$(find "${TRITON_CACHE_DIR}" -type f -name 'add_kernel.npubin')"   # exactly one path expected

cd ../tensorflow
bash build_tf.sh

cd ../ge
bash run.sh
export ASCEND_CUSTOM_OPP_PATH="$(pwd)/output:$ASCEND_CUSTOM_OPP_PATH"

cd ../tensorflow
export TRITON_ADD_FFTS_ADDR=1   # fill in per step 0: need ffts_addr = True -> 1, False -> 0
python3 ../script/run_add_custom_tf_1_15.py
```

Both variables must be set before TensorFlow starts. `TRITON_ADD_NPUBIN` must point to the `add_kernel.npubin` generated this time: `find` should return exactly one path. An empty result means `add_custom_kernel.py` did not succeed; several results mean `triton_cache` holds artifacts from repeated compilations, so clear it and regenerate, or pick one explicitly. When `TRITON_ADD_NPUBIN` is unset, the operator falls back to `./add_kernel.npubin` in the working directory, which does not exist because the test script is started from `tensorflow/`, so loading the kernel fails outright. Set `TRITON_ADD_FFTS_ADDR` according to step 0; a mismatch causes a failed launch or incorrect results. On success, the terminal prints `The result of tf and ac is the same.`

### Step-by-step Method

1. First set a sample-dedicated cache in `add_custom_kernel/` (`export TRITON_CACHE_DIR="$(pwd)/triton_cache"`) and execute `python3 add_custom_kernel.py` to generate the `npubin`, then set `TRITON_ADD_NPUBIN` to the `add_kernel.npubin` found under that directory (exactly one expected).
2. Then execute `bash build_tf.sh` in `tensorflow/` to generate `outputs/libcustom_ops.so`.
3. Next execute `bash run.sh` in `ge/` to generate `output/libcust_opapi.so` and `output/framework/tensorflow/npu_supported_ops.json`.
4. Execute `export ASCEND_CUSTOM_OPP_PATH="$(pwd)/output:$ASCEND_CUSTOM_OPP_PATH"` to add `libcust_opapi.so` directory to environment variables.
5. Set `TRITON_ADD_FFTS_ADDR` according to step 0, confirm `TRITON_ADD_NPUBIN` points to the `npubin` generated this time, then return to `tensorflow/` and run `python3 ../script/run_add_custom_tf_1_15.py`.

To change where the `npubin` is generated, set `TRITON_CACHE_DIR` first.

### FFTS Scheduling Adaptation (Controlled by `TRITON_ADD_FFTS_ADDR`, No Source Edit Needed)

`ge/src/custom_op.cpp` implements both kernel-args layouts and switches between them at run time through the environment variable `TRITON_ADD_FFTS_ADDR` (default `1`):

| Step-0 result | `TRITON_ADD_FFTS_ADDR` | args layout |
|---|---|---|
| `need ffts_addr = True` | `1` (default) | `{ffts_addr, sync_block_lock, workspace_addr, x, y, z, n, gx, gy, gz}` |
| `need ffts_addr = False` | `0` | `{sync_block_lock, workspace_addr, x, y, z, n, gx, gy, gz}` |

`ffts_addr` is the C2C control region address obtained through `aclrtGetHardwareSyncAddr`. Set `TRITON_ADD_FFTS_ADDR` according to step 0 before starting TensorFlow; no source edit or rebuild is needed. A mismatched layout can cause a failed launch or incorrect output. Each launch prints `TRITON_ADD_ARGS_LAYOUT ffts_addr=<0|1> bytes=<56|64>` for verification.

`aclrtGetHardwareSyncAddr` is supported on the Atlas A3 and Atlas A2 series. Ascend 950PR/950DT and Atlas 200I/500 A2 do not support this API. See the kernel loading and execution section of the [Runtime API Reference](https://gitcode.com/cann/runtime/blob/master/docs/zh/api_ref/README.md).

## Directory Structure and Key Files

```text
tensorflow_triton_add
├── README.md
├── add_custom_kernel
│   └── add_custom_kernel.py        // Triton Add kernel implementation and compilation entry
├── ge
│   ├── CMakeLists.txt              // GE deliverable build script
│   ├── gen_npu_supported_ops_json.sh
│   ├── run.sh                      // build only
│   └── src
│       ├── add_custom.h            // REG_OP(AddCustom)
│       └── custom_op.cpp           // Triton operator GE deliverable (args layout switched by TRITON_ADD_FFTS_ADDR)
├── tensorflow
│   ├── add_custom_triton_tf.cc     // TensorFlow-side custom operator declaration
│   └── build_tf.sh                 // TensorFlow deliverables build script
├── script
│   └── run_add_custom_tf_1_15.py   // TensorFlow test script
├── static_shape.png
└── dynamic_shape.png
```

Key files:

- `add_custom_kernel/add_custom_kernel.py` Triton Add kernel implementation and compilation entry.
- `tensorflow/add_custom_triton_tf.cc` TensorFlow-side custom operator declaration.
- `tensorflow/build_tf.sh` Compile `libcustom_ops.so`.
- `ge/src/custom_op.cpp` GE custom operator deliverable: loads the `npubin` (path from `TRITON_ADD_NPUBIN` first, otherwise `./add_kernel.npubin`) and initiates kernel execution.
- `ge/src/add_custom.h` `REG_OP(AddCustom)` prototype.
- `ge/CMakeLists.txt` Builds `libcust_opapi.so` and generates `npu_supported_ops.json`.
- `ge/run.sh` Configure, build, and install only.
- `script/run_add_custom_tf_1_15.py` TensorFlow graph execution script, responsible for numerical consistency verification.

## Core Pipeline

1. `add_custom_kernel/add_custom_kernel.py` generates the Triton kernel's `npubin`.
2. `ge/CMakeLists.txt` builds the GE deliverable `libcust_opapi.so` and generates `npu_supported_ops.json` for TensorFlow.
3. `tensorflow/build_tf.sh` builds `libcustom_ops.so`. `script/run_add_custom_tf_1_15.py` loads it and calls the Triton Add operator through TensorFlow and GE.

## Build Artifacts

- `tensorflow/outputs/libcustom_ops.so` TensorFlow-side custom operator deliverable.
- `ge/output/libcust_opapi.so` and `ge/output/op_graph/lib/<os>/<arch>/libcust_opapi.so` GE-side custom operator deliverable.
- `ge/output/framework/tensorflow/npu_supported_ops.json` Description file used by TensorFlow Adapter when loading custom operator support information.
- `add_kernel.npubin` Triton kernel compiled binary file, default written by Triton to cache directory, path can be controlled through `TRITON_CACHE_DIR`; the recommended method writes it to `add_custom_kernel/triton_cache/` and passes it to the operator through `TRITON_ADD_NPUBIN`.

## Result Verification

When successful, can observe:

- `tensorflow/outputs/libcustom_ops.so` generated.
- `ge/output/libcust_opapi.so` generated.
- `ge/output/framework/tensorflow/npu_supported_ops.json` generated.
- Terminal output includes `The result of tf and ac is the same.`.

If failed, prioritize checking:

- Whether `TRITON_ADD_FFTS_ADDR` matches the result of step 0.
- Whether `TRITON_ADD_NPUBIN` points to the correct `npubin`, and whether `find` returns exactly one `add_kernel.npubin` (when `triton_cache` holds artifacts from repeated compilations, clear it and regenerate, or set the path explicitly).
- Whether `ASCEND_CUSTOM_OPP_PATH` already includes `ge/output`.
- Whether `./outputs/libcustom_ops.so` can be accessed under test script startup directory.
- Whether TensorFlow, framework plugin package and Triton-Ascend installation match.

## Notes / Limitations

- Current sample depends on Triton-Ascend target hardware support scope, please refer to [Triton-Ascend project description](https://gitcode.com/Ascend/triton-ascend#hardware-support).
- Whether `ffts_addr` is required depends on whether the FFTS scheduling feature was enabled when the `npubin` was compiled, not on the device model. After regenerating the `npubin` (changing the device, upgrading Triton-Ascend, modifying `TRITON_CACHE_DIR` and so on), run step 0 again and update `TRITON_ADD_FFTS_ADDR` and `TRITON_ADD_NPUBIN`.
- Test script defaults to loading TensorFlow-side so from `./outputs/libcustom_ops.so` in current working directory, recommend running test script in `tensorflow/` directory.
- Sample defaults to using static shape; if need dynamic shape, can enable `compile_dynamic_mode` configuration in test script.

## Appendix

### Dynamic / Static Shape Debug Switch

In `script/run_add_custom_tf_1_15.py` can enable dynamic shape through following configuration:

```python
custom_op.parameter_map["compile_dynamic_mode"].b = True
```

### Static Shape Dump Data Configuration

In `script/run_add_custom_tf_1_15.py` can enable dump data capability through following configuration:

```python
custom_op.parameter_map["enable_dump"].b = True
custom_op.parameter_map["dump_mode"].s = tf.compat.as_bytes("all")
custom_op.parameter_map["dump_path"].s = tf.compat.as_bytes("/home/test/output")
```

### Profiling Switch

```python
custom_op.parameter_map["profiling_mode"].b = True
custom_op.parameter_map["profiling_options"].s = tf.compat.as_bytes(
    '{"output":".","training_trace":"on","task_trace":"on","hccl":"on","aicpu":"on","aic_metrics":"PipeUtilization","msproftx":"off"}'
)
```

After exporting profiling data, can use following command to view result directory:

```bash
msprof --export=on --output=${profiling_path}
cd ${profiling_path}/mindstudio_profiler_output
```

Then find `msprof_*.json` and use tools like `chrome://tracing/` to load.

### Profiling Phenomenon Description

- Static shape result illustration: ![static_shape.png](./static_shape.png)
- Dynamic shape result illustration: ![dynamic_shape.png](./dynamic_shape.png)

Under static shape can observe `MODEL_EXECUTE`, `EVENT_WAIT`, `MEMCPY_ASYNC` and other stream synchronization and data transfer processes; under dynamic shape these phenomena will be different.
