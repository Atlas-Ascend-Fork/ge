# aclSetTensorConst

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:25:34.397Z pushedAt=2026-12-16T02:04:46.463Z nl=2 -->

## Applicable Products

<!-- npu="950" id120 -->
- Ascend 950PR&950DT products: Supported
<!-- end id120 -->
<!-- npu="A3" id121 -->
- Atlas A3 products: Supported
<!-- end id121 -->
<!-- npu="910b" id122 -->
- Atlas A2 products: Supported
<!-- end id122 -->
<!-- npu="310b" id123 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id123 -->
<!-- npu="310p" id124 -->
- Atlas inference products: Supported
<!-- end id124 -->
<!-- npu="910" id125 -->
- Atlas training products: Supported
<!-- end id125 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclSetTensorConst_res.md#id1 -->

## Function Description

Sets a constant input for an operator, specifying the memory address and address length where the input tensor data is stored.

## Prototype

```c
aclError aclSetTensorConst(aclTensorDesc *desc, void *dataBuffer, size_t length)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| desc | Output | Pointer to the aclTensorDesc type.<br>Call [aclCreateTensorDesc](aclCreateTensorDesc.md) in advance to create the aclTensorDesc type. |
| dataBuffer | Input | Pointer to the memory address of the input tensor data. |
| length | Input | Length of the memory address, in bytes. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).

## Constraints

<!-- npu="950,A3,910b,910,310p,310b" id1 -->
In the Ascend EP form, memory on the Host must be allocated at dataBuffer.
<!-- end id1 -->

<!-- npu="310b" id2 -->
In the Ascend RC form, memory on the Device must be allocated at dataBuffer.
<!-- end id2 -->

<!-- npu="310p" id3 -->
In the Control CPU open form, memory on the Device must be allocated at dataBuffer.
<!-- end id3 -->

<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclSetTensorConst_res.md#id2 -->
