# Reshape

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:17:40.941Z pushedAt=2026-12-15T10:46:00.991Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Performs a reshape operation on a Tensor without changing its content.

## Prototype

```cpp
int32_t Reshape(const std::vector<int64_t> &shape)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| shape | Input | Target shape to be changed to.<br>The number of elements in shape must be the same as that in the original shape. |

## Return Value

- 0: SUCCESS.
- other: FAILED. For details, see the error codes.

## Exception Handling

None.

## Constraints

If a reshape operation is performed on the input, it may affect the normal execution of other nodes that use this input.
