# aclmdlBundleGetQueryModelNum

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:03:33.759Z pushedAt=2026-12-16T02:04:46.372Z nl=2 -->

## Applicable Products

<!-- npu="950" id134 -->
- Ascend 950PR&950DT products: Supported
<!-- end id134 -->
<!-- npu="A3" id135 -->
- Atlas A3 products: Supported
<!-- end id135 -->
<!-- npu="910b" id136 -->
- Atlas A2 products: Supported
<!-- end id136 -->
<!-- npu="310b" id137 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id137 -->
<!-- npu="310p" id138 -->
- Atlas inference products: Supported
<!-- end id138 -->
<!-- npu="910" id139 -->
- Atlas training products: Supported
<!-- end id139 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlBundleGetQueryModelNum_res.md#id1 -->

## Function Description

Queries the total number of graphs in the om/om2 model based on aclmdlBundleQueryInfo.

## Prototype

```c
aclError aclmdlBundleGetQueryModelNum(const aclmdlBundleQueryInfo *queryInfo, size_t *modelNum)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| queryInfo | Input | Data of the aclmdlBundleQueryInfo type. Call [aclmdlBundleCreateQueryInfo](aclmdlBundleCreateQueryInfo.md) in advance to create it. |
| modelNum | Output | Total number of graphs in the model. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
