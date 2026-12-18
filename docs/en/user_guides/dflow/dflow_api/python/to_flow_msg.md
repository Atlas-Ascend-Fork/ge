# to\_flow\_msg

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:57:45.320Z pushedAt=2026-12-15T10:46:01.107Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Convert a dataflow Tensor into a FlowMsg.

## Prototype

```python
to_flow_msg(self, tensor)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| tensor | Input | Dataflow Tensor to be converted. |

## Return Value

Returns a FlowMsg instance on success. Returns None on failure.

## Exception Handling

None

## Constraints

None
