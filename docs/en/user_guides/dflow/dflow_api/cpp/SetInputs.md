# SetInputs

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:23:37.688Z pushedAt=2026-12-15T10:46:01.009Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the input nodes of a FlowGraph, automatically constructs a FlowGraph based on the output connection relationships of the nodes, and returns the graph.

## Prototype

```cpp
FlowGraph &SetInputs(const std::vector<FlowOperator> &inputs)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| inputs | Input | Set of input nodes. |

## Return Value

Returns the FlowGraph with the input nodes built.

## Exception Handling

None.

## Constraints

None.
