# aclmdlCreateAIPP

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:05:42.578Z pushedAt=2026-12-16T02:04:46.381Z nl=2 -->

## Applicable Products

<!-- npu="950" id29 -->
- Ascend 950PR&950DT products: Supported
<!-- end id29 -->
<!-- npu="A3" id30 -->
- Atlas A3 products: Supported
<!-- end id30 -->
<!-- npu="910b" id31 -->
- Atlas A2 products: Supported
<!-- end id31 -->
<!-- npu="310b" id32 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id32 -->
<!-- npu="310p" id33 -->
- Atlas inference products: Supported
<!-- end id33 -->
<!-- npu="910" id34 -->
- Atlas training products: Supported
<!-- end id34 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlCreateAIPP_res.md#id1 -->

## Function Description

In dynamic AIPP scenarios, creates data of the aclmdlAIPP type based on the batch size supported by the om/om2 model to store dynamic AIPP parameters.

To destroy data of the aclmdlAIPP type, see [aclmdlDestroyAIPP](aclmdlDestroyAIPP.md).

## Prototype

```c
aclmdlAIPP *aclmdlCreateAIPP(uint64_t batchSize)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| batchSize | Input | Batch size of the original model. |

## Return Value

Returns a pointer of the aclmdlAIPP type.
