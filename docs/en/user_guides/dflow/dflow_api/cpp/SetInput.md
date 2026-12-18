# SetInput

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:23:37.345Z pushedAt=2026-12-15T10:46:01.009Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the input of a FlowNode, indicating that the src\_op-th output of src\_index is used as the dst\_index-th input of the FlowNode, and returns the FlowNode node with the input set.

## Prototype

```cpp
FlowNode &SetInput(uint32_t dst_index, const FlowOperator &src_op, uint32_t src_index = 0)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dst_index | Input | Input index of the FlowNode. |
| src_op | Input | Node of the FlowNode input, which can only be FlowNode or FlowData. |
| src_index | Input | Output index of src_op. |

## Return Value

Returns the FlowNode node with the input set.

## Exception Handling

None.

## Constraints

None.
