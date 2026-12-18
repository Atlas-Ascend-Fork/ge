# dataflow.FlowOutput

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:32:51.066Z pushedAt=2026-12-15T10:46:01.036Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Describes the output of a FlowNode.

Users do not need to define it themselves. Calling the \_\_call\_\_ method of FlowNode returns FlowOutput or Tuple\[FlowOutput\].

## Prototype

```python
FlowOutput(node, index)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| node | FlowNode | FlowNode node. For details, see [dataflow.FlowNode](dataflow-FlowNode.md). |
| index | int | Output index of the FlowNode node |

## Return Value

None is returned in normal scenarios.

## Examples

None

## Constraints

None
