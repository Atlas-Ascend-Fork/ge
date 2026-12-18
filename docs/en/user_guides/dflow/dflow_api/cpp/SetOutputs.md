# SetOutputs

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:25:38.764Z pushedAt=2026-12-15T10:46:01.015Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the output nodes of a FlowGraph and returns the graph.

## Prototype

```cpp
FlowGraph &SetOutputs(const std::vector<FlowOperator> &outputs)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| outputs | Output | Set of output nodes. |

## Return Value

Returns the FlowGraph with the output nodes set.

## Exception Handling

None.

## Constraints

None.
