# set\_balance\_scatter

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:53:39.953Z pushedAt=2026-12-15T10:46:01.094Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the balance scatter property of a node. A UDF with the balance scatter property can use balance options to set load-balanced output.

## Prototype

```python
set_balance_scatter(self) -> None
```

## Parameters

None

## Return Value

Returns None.

## Examples

```python
import dataflow as df
flow_node = df.FlowNode(...)
flow_node.set_balance_scatter()
```

## Constraints

Mutually exclusive with the [set\_balance\_gather](set_balance_gather.md) API.
