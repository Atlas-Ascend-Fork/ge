# aclmdlGetDynamicHW

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:09:47.661Z pushedAt=2026-12-16T02:04:46.399Z nl=2 -->

## Applicable Products

<!-- npu="A3" id512 -->
- Atlas A3 products: Supported
<!-- end id512 -->
<!-- npu="910b" id513 -->
- Atlas A2 products: Supported
<!-- end id513 -->
<!-- npu="310b" id514 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id514 -->
<!-- npu="310p" id515 -->
- Atlas inference products: Supported
<!-- end id515 -->
<!-- npu="910" id516 -->
- Atlas training products: Supported
<!-- end id516 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlGetDynamicHW_res.md#id1 -->

## Function Description

Obtains the dynamic width/height information supported by the model based on the om/om2 model description information.

## Prototype

```c
aclError aclmdlGetDynamicHW(const aclmdlDesc *modelDesc, size_t index, aclmdlHW *hw)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| modelDesc | Input | Pointer to the aclmdlDesc type.<br>Call the [aclmdlCreateDesc](aclmdlCreateDesc.md) API in advance to create data of the aclmdlDesc type. |
| index | Input | Reserved parameter, which is not used currently. Set it to -1. |
| hw | Output | When hwCount is 0, tier information is not supported, and the tiers in the model prevail. |

<br>

The aclmdlHW type is defined as follows:

```c
const int ACL_MAX_HW_NUM = 128;
typedef struct aclmdlHW {
    uint64_t hw[ACL_MAX_HW_NUM][2]; /** Specific gear levels supported in the model. In each gear level, array subscript 0 represents the height and subscript 1 represents the width. */
} aclmdlHW;
```

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
