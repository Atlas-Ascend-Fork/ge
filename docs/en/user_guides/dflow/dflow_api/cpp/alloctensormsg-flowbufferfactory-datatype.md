# AllocTensorMsg (FlowBufferFactory Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:46:11.193Z pushedAt=2026-12-15T10:46:00.903Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Requests a FlowMsg based on the shape, data type, and alignment size.

## Prototype

```cpp
FlowMsgPtr AllocTensorMsg(const std::vector<int64_t> &shape, DataType data_type, uint32_t align = 512U)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| shape | Input | Shape of the Tensor FlowMsg. |
| data_type | Input | DataType of the Tensor FlowMsg. |
| align | Input | Alignment size of the applied memory address. The value range is [32, 64, 128, 256, 512, 1024]. This parameter is currently reserved. |

## Return Value

Pointer to the applied FlowMsg.

## Exception Handling

If the FlowMsg pointer cannot be obtained, NULL is returned.

## Constraints

None.
