# FlowNode Constructor and Destructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:54:14.950Z pushedAt=2026-12-15T10:46:00.925Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

FlowNode constructor and destructor. The constructor returns a FlowNode node.

## Prototype

```cpp
FlowNode(const char *name, uint32_t input_num, uint32_t output_num)
~FlowNode() override
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Name of the compute node, which must be unique in the entire graph. |
| input_num | Input | Number of inputs of the node. |
| output_num | Input | Number of outputs of the node. |

## Return Value

Returns a FlowNode node.

## Exception Handling

None.

## Constraints

None.
