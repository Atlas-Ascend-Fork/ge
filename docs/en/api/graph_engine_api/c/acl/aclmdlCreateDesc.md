# aclmdlCreateDesc

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:06:38.520Z pushedAt=2026-12-16T02:04:46.385Z nl=2 -->

## Applicable Products

<!-- npu="950" id344 -->
- Ascend 950PR&950DT products: Supported
<!-- end id344 -->
<!-- npu="A3" id345 -->
- Atlas A3 products: Supported
<!-- end id345 -->
<!-- npu="910b" id346 -->
- Atlas A2 products: Supported
<!-- end id346 -->
<!-- npu="310b" id347 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id347 -->
<!-- npu="310p" id348 -->
- Atlas inference products: Supported
<!-- end id348 -->
<!-- npu="910" id349 -->
- Atlas training products: Supported
<!-- end id349 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlCreateDesc_res.md#id1 -->

## Function Description

Creates data of the aclmdlDesc type to describe model information.

To destroy data of the aclmdlDesc type, see [aclmdlDestroyDesc](aclmdlDestroyDesc.md).

## Prototype

```c
aclmdlDesc* aclmdlCreateDesc()
```

## Parameters

None

## Return Value

Returns a pointer of the aclmdlDesc type.
