# aclmdlDestroyDesc

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:07:16.164Z pushedAt=2026-12-16T02:04:46.388Z nl=2 -->

## Applicable Products

<!-- npu="950" id400 -->
- Ascend 950PR&950DT products: Supported
<!-- end id400 -->
<!-- npu="A3" id401 -->
- Atlas A3 products: Supported
<!-- end id401 -->
<!-- npu="910b" id402 -->
- Atlas A2 products: Supported
<!-- end id402 -->
<!-- npu="310b" id403 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id403 -->
<!-- npu="310p" id404 -->
- Atlas inference products: Supported
<!-- end id404 -->
<!-- npu="910" id405 -->
- Atlas training products: Supported
<!-- end id405 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlDestroyDesc_res.md#id1 -->

## Function Description

Destroys the aclmdlDesc data created by the [aclmdlCreateDesc](aclmdlCreateDesc.md) API.

## Prototype

```c
aclError aclmdlDestroyDesc(aclmdlDesc *modelDesc)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| modelDesc | Input | Pointer to the aclmdlDesc object to be destroyed. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
