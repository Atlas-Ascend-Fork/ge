# get\_tensor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:47:02.269Z pushedAt=2026-12-15T10:46:01.077Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the tensor object in FlowMsg.

## Prototype

```python
get_tensor() -> dataflow.Tensor
```

## Parameters

None

## Return Value

Returns an object of the dataflow.Tensor type.

## Exception Handling

None

## Constraints

If FlowMsg is empty, tensor returns None.
