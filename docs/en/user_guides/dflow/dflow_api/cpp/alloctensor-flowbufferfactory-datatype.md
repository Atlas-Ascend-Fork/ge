# AllocTensor (FlowBufferFactory Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:45:37.128Z pushedAt=2026-12-15T10:46:00.900Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Allocates a Tensor based on the shape, data type, and alignment size.

## Prototype

```cpp
std::shared_ptr<Tensor> AllocTensor(const std::vector<int64_t> &shape, DataType data_type, uint32_t align = 512U)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| shape | Input | Shape of the Tensor. |
| data_type | Input | DataType of the Tensor. |
| align | Input | Alignment size of the applied memory address. The value range is [32, 64, 128, 256, 512, 1024]. This parameter is currently reserved. |

## Return Value

Pointer to the allocated Tensor.

## Exception Handling

If the Tensor pointer cannot be obtained, NULL is returned.

## Constraints

None.
