# Custom AICPU Interface Migration Compatibility

The default case matches the reported MindSpore PyNative/O0 failure: float32
gradient shape `(2, 1, 5, 5)`, edge paddings `(1, 2, 0, 2)`. The expected output
is `[[[[2, 3], [2, 3], [6, 9]]]] * 2`, shape `(2, 1, 3, 2)`, sum `50`.

Use MindSpore 2.12.0 from commit `09df171a` with matching CANN and 910B OPP.
The reporter's CPython 3.12 aarch64 wheel SHA-256 is
`668c34084d11833c8e301dbfe85da4be2486b4dcd1088f24835d4fb4ca0e63d8`.
Source the chosen CANN environment before running:

```bash
MS_DISABLE_KERNEL_BACKOFF=1 ASCEND_GLOBAL_LOG_LEVEL=1 ASCEND_SLOG_PRINT_TO_STDOUT=1 \
  python3 -u tests/python_tests/repro_padv3grad_edge.py --device-id 0 \
  > padv3grad_single.log 2>&1
```

The original 9.3.0.P009 runtime rejects a custom fallback task without an
embedded binary in `BuildCCArgsBinHandle`, reported as E19999. Absence of that
attribute does not mean the SO is absent: legacy tasks can refer to installed
or externally preloaded SOs by name.

The compiler fix applies the existing SO packaging policy to custom fallback
tasks in `CompileOp`, including configured built-in CPU SO packaging. Tasks with
embedded SOs use the new ACL launch path. For other custom tasks,
an absent binary leaves a null handle and uses
`rtAicpuKernelLaunchExWithArgs` with the original custom kernel type and flag.
A present binary still uses ACL binary/function handles and lease management.
Binary load, function registration, or new-interface launch errors are returned
without retrying through the legacy interface. The legacy branch provides
temporary execution compatibility and does not support process snapshots.

## Graph Scenarios

```bash
MS_DISABLE_KERNEL_BACKOFF=1 python3 tests/python_tests/repro_padv3grad_edge.py --graph
MS_DISABLE_KERNEL_BACKOFF=1 python3 tests/python_tests/repro_padv3grad_edge.py --graph --mixed
MS_DISABLE_KERNEL_BACKOFF=1 python3 tests/python_tests/repro_padv3grad_edge.py --graph --mixed --dynamic
```

On the reproduction installation, the float64 node uses normal custom AICPU
graph optimization, while the dynamic float32 node also prepares an AI Core
fallback through CompileOp. The mixed dynamic graph exercises both paths in one
graph. They are different nodes; selection must be checked in logs on other
framework/OPP versions. Merely passing numerical checks does not establish which
implementation ran.

Expected Init logging for a name-based task includes
`has no embedded custom aicpu binary, use compatible launch`. If that task
actually executes, Main logging includes `with compatible, kernel_type is 7`.
Normal model-packaged tasks should retain `with new interface` logging.

## Host And Unit Checks

```bash
python3 tests/python_tests/repro_padv3grad_edge.py --reference-only
env -u LD_LIBRARY_PATH -u ASCEND_OPP_PATH \
  cmake-build-gcov/tests/ge/ut/ge/runtime/fast_v2/ut_fast_runtime2_test \
  --gtest_filter='AicpuBinLifecycleUT.*:AicpuKernelLaunchUT.*'
```

Build the test target first. Coverage includes absent binaries regardless of
custom flag, legacy Main/memcpy function names and launch flags, legacy launch
failure propagation, loaded-binary failure without fallback, and lease release
when switching from binary to name-based execution. The existing ordinary CC/TF
and shared binary lifetime tests remain in the same suites.
