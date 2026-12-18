# aclmdlBundleCreateQueryInfo

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:02:55.833Z pushedAt=2026-12-16T02:04:46.369Z nl=2 -->

## Applicable Products

<!-- npu="950" id1175 -->
- Ascend 950PR&950DT products: Supported
<!-- end id1175 -->
<!-- npu="A3" id1176 -->
- Atlas A3 products: Supported
<!-- end id1176 -->
<!-- npu="910b" id1177 -->
- Atlas A2 products: Supported
<!-- end id1177 -->
<!-- npu="310b" id1178 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id1178 -->
<!-- npu="310p" id1179 -->
- Atlas inference products: Supported
<!-- end id1179 -->
<!-- npu="910" id1180 -->
- Atlas training products: Supported
<!-- end id1180 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlBundleCreateQueryInfo_res.md#id1 -->

## Function Description

Creates data of the aclmdlBundleQueryInfo type, which represents om/om2 model description information.

To destroy data of the aclmdlBundleQueryInfo type, see [aclmdlBundleDestroyQueryInfo](aclmdlBundleDestroyQueryInfo.md).

## Prototype

```c
aclmdlBundleQueryInfo *aclmdlBundleCreateQueryInfo()
```

## Parameters

None

## Return Value

Returns a pointer of the aclmdlBundleQueryInfo type.
