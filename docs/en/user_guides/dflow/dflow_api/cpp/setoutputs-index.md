# SetOutputs (index)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:25:24.138Z pushedAt=2026-12-15T10:46:01.014Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the association between a FlowNode in a FlowGraph and the output index of the FlowNode, and returns the graph. It is commonly used to set partial outputs of a FlowNode. For example, if FlowNode1 has two outputs but only one output of FlowNode1 is required as the input of FlowNode2, an output index of FlowNode1 can be set in this case.

## Prototype

```cpp
FlowGraph &SetOutputs(const std::vector<std::pair<FlowOperator, std::vector<size_t>>> &output_indexes)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| output_indexes | Input | Set of associations between output nodes and node output indexes. |

## Return Value

Returns the FlowGraph with the associations between output nodes and node output indexes set.

## Exception Handling

None.

## Constraints

None.
