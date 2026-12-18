# aclmdlGetNumOutputs

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:12:56.971Z pushedAt=2026-12-16T02:04:46.409Z nl=2 -->

## Applicable Products

<!-- npu="950" id1014 -->
- Ascend 950PR&950DT products: Supported
<!-- end id1014 -->
<!-- npu="A3" id1015 -->
- Atlas A3 products: Supported
<!-- end id1015 -->
<!-- npu="910b" id1016 -->
- Atlas A2 products: Supported
<!-- end id1016 -->
<!-- npu="310b" id1017 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id1017 -->
<!-- npu="310p" id1018 -->
- Atlas inference products: Supported
<!-- end id1018 -->
<!-- npu="910" id1019 -->
- Atlas training products: Supported
<!-- end id1019 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlGetNumOutputs_res.md#id1 -->

## Function Description

Obtains the number of model outputs based on the om/om2 model description information.

## Prototype

```c
size_t aclmdlGetNumOutputs(aclmdlDesc *modelDesc)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| modelDesc | Input | Pointer to the aclmdlDesc type.<br>Call the [aclmdlCreateDesc](aclmdlCreateDesc.md) API in advance to create data of the aclmdlDesc type. |

## Return Value

Number of outputs of the model.
