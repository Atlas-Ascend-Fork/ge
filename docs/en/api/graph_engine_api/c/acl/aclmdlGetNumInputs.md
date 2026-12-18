# aclmdlGetNumInputs

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:12:47.522Z pushedAt=2026-12-16T02:04:46.408Z nl=2 -->

## Applicable Products

<!-- npu="950" id211 -->
- Ascend 950PR&950DT products: Supported
<!-- end id211 -->
<!-- npu="A3" id212 -->
- Atlas A3 products: Supported
<!-- end id212 -->
<!-- npu="910b" id213 -->
- Atlas A2 products: Supported
<!-- end id213 -->
<!-- npu="310b" id214 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id214 -->
<!-- npu="310p" id215 -->
- Atlas inference products: Supported
<!-- end id215 -->
<!-- npu="910" id216 -->
- Atlas training products: Supported
<!-- end id216 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlGetNumInputs_res.md#id1 -->

## Function Description

Obtains the number of model inputs based on the om/om2 model description information.

## Prototype

```c
size_t aclmdlGetNumInputs(aclmdlDesc *modelDesc)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| modelDesc | Input | Pointer to the aclmdlDesc type.<br>Call the [aclmdlCreateDesc](aclmdlCreateDesc.md) API in advance to create data of the aclmdlDesc type. |

## Return Value

Returns the number of model inputs.
