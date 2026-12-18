# aclmdlBundleDestroyQueryInfo

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:03:04.050Z pushedAt=2026-12-16T02:04:46.370Z nl=2 -->

## Applicable Products

<!-- npu="950" id351 -->
- Ascend 950PR&950DT products: Supported
<!-- end id351 -->
<!-- npu="A3" id352 -->
- Atlas A3 products: Supported
<!-- end id352 -->
<!-- npu="910b" id353 -->
- Atlas A2 products: Supported
<!-- end id353 -->
<!-- npu="310b" id354 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id354 -->
<!-- npu="310p" id355 -->
- Atlas inference products: Supported
<!-- end id355 -->
<!-- npu="910" id356 -->
- Atlas training products: Supported
<!-- end id356 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlBundleDestroyQueryInfo_res.md#id1 -->

## Function Description

Destroys the aclmdlBundleQueryInfo data created by the [aclmdlBundleCreateQueryInfo](aclmdlBundleCreateQueryInfo.md) API.

## Prototype

```c
aclError aclmdlBundleDestroyQueryInfo(aclmdlBundleQueryInfo *queryInfo)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| queryInfo | Input | Pointer to the aclmdlBundleQueryInfo object to be destroyed. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
