# aclGetTensorDescType

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:02:41.220Z pushedAt=2026-12-16T02:04:46.368Z nl=2 -->

## Applicable Products

<!-- npu="950" id99 -->
- Ascend 950PR&950DT products: Supported
<!-- end id99 -->
<!-- npu="A3" id100 -->
- Atlas A3 products: Supported
<!-- end id100 -->
<!-- npu="910b" id101 -->
- Atlas A2 products: Supported
<!-- end id101 -->
<!-- npu="310b" id102 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id102 -->
<!-- npu="310p" id103 -->
- Atlas inference products: Supported
<!-- end id103 -->
<!-- npu="910" id104 -->
- Atlas training products: Supported
<!-- end id104 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclGetTensorDescType_res.md#id1 -->

## Function Description

Obtains the data type in the tensor description.

## Prototype

```c
aclDataType aclGetTensorDescType(const aclTensorDesc *desc)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| desc | Input | Pointer to the aclTensorDesc type.<br>Call [aclCreateTensorDesc](aclCreateTensorDesc.md) in advance to create the aclTensorDesc type. |

## Return Value

Returns the data type of the specified tensor description, which is of the aclDataType type.
