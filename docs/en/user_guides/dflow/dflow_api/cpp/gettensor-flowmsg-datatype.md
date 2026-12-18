# GetTensor (FlowMsg Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:06:00.048Z pushedAt=2026-12-15T10:46:00.959Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Gets the Tensor pointer in FlowMsg.

## Prototype

```cpp
Tensor *GetTensor() const
```

## Parameters

None

## Return Value

Returns a Tensor type pointer.

## Exception Handling

None.

## Constraints

A Tensor type pointer can be obtained only when the message type is TENSOR\_DATA\_TYPE; otherwise, NULL is returned.
