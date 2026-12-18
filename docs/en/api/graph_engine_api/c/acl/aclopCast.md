# aclopCast

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:20:03.432Z pushedAt=2026-12-16T02:04:46.439Z nl=2 -->

## Applicable Products

<!-- npu="950" id650 -->
- Ascend 950PR&950DT products: Not supported
<!-- end id650 -->
<!-- npu="A3" id651 -->
- Atlas A3 products: Supported
<!-- end id651 -->
<!-- npu="910b" id652 -->
- Atlas A2 products: Supported
<!-- end id652 -->
<!-- npu="310b" id653 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id653 -->
<!-- npu="310p" id654 -->
- Atlas inference products: Supported
<!-- end id654 -->
<!-- npu="910" id655 -->
- Atlas training products: Supported
<!-- end id655 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclopCast_res.md#id1 -->

## Function Description

Converts the data type of the input data. This is an asynchronous API.

## Prototype

```c
aclError aclopCast(const aclTensorDesc *srcDesc,
const aclDataBuffer *srcBuffer,
const aclTensorDesc *dstDesc,
aclDataBuffer *dstBuffer,
uint8_t truncate,
aclrtStream stream)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| srcDesc | Input | Pointer to the input tensor descriptor. See [aclTensorDesc](aclTensorDesc.md) for the type definition. |
| srcBuffer | Input | Pointer to the input tensor. See aclDataBuffer for the type definition. |
| dstDesc | Input | Pointer to the output tensor descriptor. See [aclTensorDesc](aclTensorDesc.md) for the type definition. |
| dstBuffer | Output | Pointer to the output tensor. See aclDataBuffer for the type definition. |
| truncate | Input | Reserved. |
| stream | Input | Stream on which the operator runs. See aclrtStream for the type definition. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
