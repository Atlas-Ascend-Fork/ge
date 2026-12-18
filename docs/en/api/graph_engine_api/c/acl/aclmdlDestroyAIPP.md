# aclmdlDestroyAIPP

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:06:55.160Z pushedAt=2026-12-16T02:04:46.386Z nl=2 -->

## Applicable Products

<!-- npu="950" id832 -->
- Ascend 950PR&950DT products: Supported
<!-- end id832 -->
<!-- npu="A3" id833 -->
- Atlas A3 products: Supported
<!-- end id833 -->
<!-- npu="910b" id834 -->
- Atlas A2 products: Supported
<!-- end id834 -->
<!-- npu="310b" id835 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id835 -->
<!-- npu="310p" id836 -->
- Atlas inference products: Supported
<!-- end id836 -->
<!-- npu="910" id837 -->
- Atlas training products: Supported
<!-- end id837 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlDestroyAIPP_res.md#id1 -->

## Function Description

Destroys the aclmdlAIPP data created by the [aclmdlCreateAIPP](aclmdlCreateAIPP.md) API.

## Prototype

```c
aclError aclmdlDestroyAIPP(const aclmdlAIPP *aippParmsSet)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| aippParmsSet | Input | Pointer to the aclmdlAIPP object to be destroyed. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
