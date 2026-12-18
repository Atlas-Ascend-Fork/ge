# GetTensorList

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:06:04.947Z pushedAt=2026-12-15T10:46:00.960Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Returns the pointer list of all Tensors in FlowMsg.

## Prototype

```cpp
virtual const std::vector<Tensor *> GetTensorList() const
```

## Parameters

None

## Return Value

List of all Tensor pointers.

## Exception Handling

None.

## Constraints

None.
