# AllocTensorMsg (MetaRunContext Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:46:32.146Z pushedAt=2026-12-15T10:46:00.904Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Requests a Tensor-type msg based on the shape and data type. This function is called by [Proc](Proc.md).

## Prototype

```cpp
std::shared_ptr<FlowMsg> AllocTensorMsg(const std::vector<int64_t> &shape, TensorDataType dataType)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| Shape | Input | Shape of the Tensor. |
| dataType | Input | Data type of the Tensor. |

## Return Value

Pointer to the allocated Tensor.

## Exception Handling

If the Tensor pointer cannot be obtained, NULL is returned.

## Constraints

None.
