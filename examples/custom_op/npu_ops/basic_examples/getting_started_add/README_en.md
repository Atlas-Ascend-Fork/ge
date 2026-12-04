# Getting Started with GE Native Custom Add

[中文](README.md)

The first lesson for GE integration: one Add operator walks through registration, shape/dtype inference, execution and result verification. This directory provides independent C++ and Python run entries sharing the same math contract and kernel source: two inputs and one output, all `[8192]`, `DT_FLOAT`, `FORMAT_ND`, computing `z[i] = x[i] + y[i]`; self-check cases: two data groups on one graph (first run, second run) comparing all 8192 elements + wrong length/dtype rejected before kernel launch.

- [cpp](./cpp/README_en.md): C++ entry. `REG_OP` prototype + `REG_AUTO_MAPPING_OP` registration (`ShapeInferOp` / `EagerExecuteOp`), CMake ASC toolchain builds the delivery package, GE Session driver runs the self-checks.
- [python](./python/README_en.md): Python entry. `@register_op` (`infer_meta`) + `@register_op_impl` (`execute`), GraphBuilder graph building; `execute` launches the precompiled kernel on the framework stream through a ctypes-loaded launcher.
- [kernel/add.asc](./kernel/add.asc): the fixed-length Add kernel source and C launcher interface (`LaunchGettingStartedAdd`) shared by both languages, fixed 8 blocks of 1024 elements each.

Run `bash run.sh` in either entry directory to build, install and self-check; on success it prints `PASS: 4 cases (first run, second run, wrong length rejected, wrong dtype rejected)` and exits 0, build/execute/verify failure exits 1, missing prerequisite exits 2.
