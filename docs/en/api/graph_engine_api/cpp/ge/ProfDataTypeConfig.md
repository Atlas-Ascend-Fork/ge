# ProfDataTypeConfig

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T06:42:20.304Z pushedAt=2026-12-16T02:04:46.496Z nl=2 -->

Profiling data type configuration file. The header file is located in **include/ge/ge\_prof.h** under the file storage path after CANN software installation.

```c++
enum ProfDataTypeConfig {
  kProfTaskTime,          = 0x0002,      // Collect operator dispatch time, operator execution time, and basic operator information data to provide more comprehensive performance analysis data.
  kProfAiCoreMetrics,     = 0x0004,      // AI Core data.
  kProfAicpu,             = 0x0008,      // AI CPU data. Not supported in the current version.
  kProfL2cache,            = 0x0010,      // L2 cache sampling data.
  kProfHccl,              = 0x0020,      // Collective communication data.
  kProfTrainingTrace,     = 0x0040,      // Iteration trace data.
  kProfTaskTimeL0,        = 0x0800,      // Collect operator dispatch time and operator execution time. Compared with kProfTaskTime, this option does not collect basic operator information data, so it incurs lower performance overhead during collection and can measure the related time data more accurately.
};
```
