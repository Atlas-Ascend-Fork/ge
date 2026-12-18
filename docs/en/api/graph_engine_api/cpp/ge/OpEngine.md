# OpEngine

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T06:40:53.791Z pushedAt=2026-12-16T02:04:46.495Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: **\#include <graph/custom\_op.h\>**
- Library file: **libgraph.so**

## Function Description

Enumeration for registering the engine of a custom operator. It is used with the `REG_OP_WITH_PRIORITY` macro and the 5-parameter constructor of [`CustomOpCreatorRegister`](CustomOpCreatorRegister/CustomOpCreatorRegister_constructor_and_destructor.md) that specifies the engine parameter, to declare which execution engine the operator is registered to.

## Enumeration Definition

```c++
enum class OpEngine : uint32_t {
  kCustom = 0,
  kAiCore,
  kFftsPlus,
  kVectorCore,
  kDsa,
  kRts,
  kRtsFftsPlus,
  kHccl,
  kAiCpuFftsPlus,
  kAiCpuAscendFftsPlus,
  kAiCpuAscend,
  kAiCpu,
  kDvpp,
  kGeLocal,
  kHostCpu = 14,
};
```

## Enum Value Description

| Enum Value | Value | Description |
| :----------- | :------: | :----------- |
| kCustom | 0 | Custom engine. |
| kAiCore | 1 | AI Core (Cube/Vector core). |
| kFftsPlus | 2 | FFTS Plus pipeline engine. |
| kVectorCore | 3 | Vector core. |
| kDsa | 4 | DSA engine. |
| kRts | 5 | RTS runtime engine. |
| kRtsFftsPlus | 6 | FFTS Plus on the RTS side. |
| kHccl | 7 | HCCL communication engine. |
| kAiCpuFftsPlus | 8 | FFTS Plus on the AI CPU side. |
| kAiCpuAscendFftsPlus | 9 | FFTS Plus in AI CPU Ascend form. |
| kAiCpuAscend | 10 | AI CPU Ascend form. |
| kAiCpu | 11 | AI CPU. |
| kDvpp | 12 | DVPP (Digital Vision Preprocessing). |
| kGeLocal | 13 | GE local engine. |
| kHostCpu | 14 | Host CPU. |

## Constraints

- The availability of each engine depends on the chip model. During actual deployment, the runtime query result prevails.
