# SetBlockDim

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:12:08.463Z pushedAt=2026-12-16T02:04:46.558Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/kernel\_launch\_info.h\>
- Library file: libregister.so

## Function Description

Sets the operator **BlockDim**.

## Prototype

```c++
graphStatus SetBlockDim(uint32_t block_dim)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| block_dim | Input | Operator **BlockDim**. |

## Return Value

Returns "ge::GRAPH\_SUCCESS" on success.

For the definition of **graphStatus**, see [ge::graphStatus](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md).

## Constraints

None

## Examples

```c++
graphStatus Mc2GenTaskCallback(const gert::ExeResGenerationContext *context,
    std::vector<std::vector<uint8_t>> &tasks) {
  ...
  auto aicpu_task = KernelLaunchInfo::CreateAicpuKfcTask(context,
      "libccl_kernel.so", "RunAicpuKfcSrvLaunch");
  aicpu_task.SetBlockDim(4);
  ...
}
```
