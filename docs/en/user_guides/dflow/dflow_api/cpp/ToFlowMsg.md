# ToFlowMsg

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:28:57.145Z pushedAt=2026-12-15T10:46:01.025Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Converts the input Tensor into a FlowMsg that carries the Tensor.

## Prototype

```cpp
virtual std::shared_ptr<FlowMsg> ToFlowMsg(std::shared_ptr<Tensor> tensor)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| tensor | Input | Pointer to the Tensor. |

## Return Value

Pointer to the converted FlowMsg.

## Exception Handling

Returns NULL if the conversion fails.

## Constraints

None.
