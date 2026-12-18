# aclmdlGetAippDataSize

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:08:32.584Z pushedAt=2026-12-16T02:04:46.393Z nl=2 -->

## Applicable Products

<!-- npu="950" id972 -->
- Ascend 950PR&950DT products: Supported
<!-- end id972 -->
<!-- npu="A3" id973 -->
- Atlas A3 products: Supported
<!-- end id973 -->
<!-- npu="910b" id974 -->
- Atlas A2 products: Supported
<!-- end id974 -->
<!-- npu="310b" id975 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id975 -->
<!-- npu="310p" id976 -->
- Atlas inference products: Supported
<!-- end id976 -->
<!-- npu="910" id977 -->
- Atlas training products: Supported
<!-- end id977 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlGetAippDataSize_res.md#id1 -->

## Function Description

Obtains the memory size required for dynamic AIPP input data based on batchSize.

## Prototype

```c
aclError aclmdlGetAippDataSize(uint64_t batchSize, size_t *size)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| batchSize | Input | Batch size of the original model. |
| size | Output | Memory size, in bytes. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
