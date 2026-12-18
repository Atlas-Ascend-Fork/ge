# aclSetTensorShape

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:26:22.394Z pushedAt=2026-12-16T02:04:46.471Z nl=2 -->

## Applicable Products

<!-- npu="950" id762 -->
- Ascend 950PR&950DT products: Supported
<!-- end id762 -->
<!-- npu="A3" id763 -->
- Atlas A3 products: Supported
<!-- end id763 -->
<!-- npu="910b" id764 -->
- Atlas A2 products: Supported
<!-- end id764 -->
<!-- npu="310b" id765 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id765 -->
<!-- npu="310p" id766 -->
- Atlas inference products: Supported
<!-- end id766 -->
<!-- npu="910" id767 -->
- Atlas training products: Not supported
<!-- end id767 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclSetTensorShape_res.md#id1 -->

## Function Description

After you call [aclCreateTensorDesc](aclCreateTensorDesc.md) to create the tensor description, you can call aclSetTensorShape to set the dims information used when the AI processor processes the tensor internally.

For example, if the original format of an operator is NHWC (the original shape is 4-dimensional) or NDHWC (the original shape is 5-dimensional), the format is automatically converted during model conversion or online network construction to improve data access efficiency. The original data format is converted to the format used for computation inside the processor (NC1HWC0 or NDC1HWC0), and the shape is inferred for internal computation.

## Prototype

```c
aclError aclSetTensorShape(aclTensorDesc *desc, int numDims, const int64_t *dims)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| desc | Output | Pointer to the aclTensorDesc type.<br>Call [aclCreateTensorDesc](aclCreateTensorDesc.md) in advance to create the aclTensorDesc type. |
| numDims | Input | Number of dims dimensions to set. |
| dims | Input | Pointer to dims. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
