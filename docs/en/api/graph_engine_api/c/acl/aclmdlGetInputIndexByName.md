# aclmdlGetInputIndexByName

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:11:53.655Z pushedAt=2026-12-16T02:04:46.406Z nl=2 -->

## Applicable Products

<!-- npu="950" id867 -->
- Ascend 950PR&950DT products: Supported
<!-- end id867 -->
<!-- npu="A3" id868 -->
- Atlas A3 products: Supported
<!-- end id868 -->
<!-- npu="910b" id869 -->
- Atlas A2 products: Supported
<!-- end id869 -->
<!-- npu="310b" id870 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id870 -->
<!-- npu="310p" id871 -->
- Atlas inference products: Supported
<!-- end id871 -->
<!-- npu="910" id872 -->
- Atlas training products: Supported
<!-- end id872 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlGetInputIndexByName_res.md#id1 -->

## Function Description

Obtains the index of the corresponding input based on the input name in the om/om2 model.

## Prototype

```c
aclError aclmdlGetInputIndexByName(const aclmdlDesc *modelDesc, const char *name, size_t *index)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| modelDesc | Input | Pointer to the aclmdlDesc type.<br>Call the [aclmdlCreateDesc](aclmdlCreateDesc.md) API in advance to create data of the aclmdlDesc type. |
| name | Input | Pointer to the input name. |
| index | Output | Pointer to the input index. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
