# aclGetTensorDescElementCount

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:01:48.243Z pushedAt=2026-12-16T02:04:46.364Z nl=2 -->

## Applicable Products

<!-- npu="950" id1000 -->
- Ascend 950PR&950DT products: Supported
<!-- end id1000 -->
<!-- npu="A3" id1001 -->
- Atlas A3 products: Supported
<!-- end id1001 -->
<!-- npu="910b" id1002 -->
- Atlas A2 products: Supported
<!-- end id1002 -->
<!-- npu="310b" id1003 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id1003 -->
<!-- npu="310p" id1004 -->
- Atlas inference products: Supported
<!-- end id1004 -->
<!-- npu="910" id1005 -->
- Atlas training products: Supported
<!-- end id1005 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclGetTensorDescElementCount_res.md#id1 -->

## Function Description

Obtains the number of elements in a tensor description.

## Prototype

```c
size_t aclGetTensorDescElementCount(const aclTensorDesc *desc)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| desc | Input | Pointer to the aclTensorDesc type.<br>Call [aclCreateTensorDesc](aclCreateTensorDesc.md) in advance to create the aclTensorDesc type. |

## Return Value

Returns the number of elements in the specified tensor description.
