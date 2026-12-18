# add\_process\_point

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:30:14.812Z pushedAt=2026-12-15T10:46:01.028Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Adds a mapped pp to a FlowNode. A FlowNode can add only one pp. After the pp is added, the input/output of the FlowNode and the input/output of the pp are mapped in sequence by default.

## Prototype

```python
add_process_point(pp)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| pp | Union[GraphProcessPoint, FuncProcessPoint] | Processing point mapped to the FlowNode. It can be a [GraphProcessPoint](dataflow-GraphProcessPoint.md) or a [FuncProcessPoint](dataflow-FuncProcessPoint.md). |

## Return Value

None is returned in normal scenarios.

Returns "TypeError" if the parameter type is incorrect.

## Examples

```python
import dataflow as df
pp = df.FuncProcessPoint(...)
flow_node = df.FlowNode(...)
flow_node.add_process_point(pp)
```

## Constraints

The number of inputs and outputs of the added PP is consistent with that of the FlowNode.
