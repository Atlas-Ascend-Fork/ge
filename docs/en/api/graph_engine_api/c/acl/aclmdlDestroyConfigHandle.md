# aclmdlDestroyConfigHandle

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:07:02.724Z pushedAt=2026-12-16T02:04:46.387Z nl=2 -->

## Applicable Products

<!-- npu="950" id1028 -->
- Ascend 950PR&950DT products: Supported
<!-- end id1028 -->
<!-- npu="A3" id1029 -->
- Atlas A3 products: Supported
<!-- end id1029 -->
<!-- npu="910b" id1030 -->
- Atlas A2 products: Supported
<!-- end id1030 -->
<!-- npu="310b" id1031 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id1031 -->
<!-- npu="310p" id1032 -->
- Atlas inference products: Supported
<!-- end id1032 -->
<!-- npu="910" id1033 -->
- Atlas training products: Supported
<!-- end id1033 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlDestroyConfigHandle_res.md#id1 -->

## Function Description

Destroys the aclmdlConfigHandle data created by the [aclmdlCreateConfigHandle](aclmdlCreateConfigHandle.md) API.

## Prototype

```c
aclError aclmdlDestroyConfigHandle(aclmdlConfigHandle *handle)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| handle | Input | Pointer to the aclmdlConfigHandle to be destroyed. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
