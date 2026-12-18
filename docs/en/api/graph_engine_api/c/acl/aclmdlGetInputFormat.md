# aclmdlGetInputFormat

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:11:37.946Z pushedAt=2026-12-16T02:04:46.405Z nl=2 -->

## Applicable Products

<!-- npu="950" id456 -->
- Ascend 950PR&950DT products: Supported
<!-- end id456 -->
<!-- npu="A3" id457 -->
- Atlas A3 products: Supported
<!-- end id457 -->
<!-- npu="910b" id458 -->
- Atlas A2 products: Supported
<!-- end id458 -->
<!-- npu="310b" id459 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id459 -->
<!-- npu="310p" id460 -->
- Atlas inference products: Supported
<!-- end id460 -->
<!-- npu="910" id461 -->
- Atlas training products: Supported
<!-- end id461 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlGetInputFormat_res.md#id1 -->

## Function Description

Obtains the Format of a specified input in the model based on the om/om2 model description.

## Prototype

```c
aclFormat aclmdlGetInputFormat(const aclmdlDesc *modelDesc, size_t index)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| modelDesc | Input | Pointer to the aclmdlDesc type.<br>Call the [aclmdlCreateDesc](aclmdlCreateDesc.md) API in advance to create data of the aclmdlDesc type. |
| index | Input | Specifies the index of the input whose Format is to be obtained. The value of index starts from 0. |

## Return Value

Returns the Format of the specified input, of the aclFormat type.
