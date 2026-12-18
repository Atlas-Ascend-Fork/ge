# fnode

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:39:00.918Z pushedAt=2026-12-15T10:46:01.054Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Generates a FlowNode based on the current GraphProcessPoint and returns a FlowNode object.

## Prototype

```python
fnode(input_num, output_num, name=None)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| input_num | int | Number of inputs of the node. |
| output_num | int | Number of outputs of the node. |
| name | str | Name of the node. The framework automatically ensures name uniqueness. If not set, names such as FlowNode, FlowNode_1, FlowNode_2, ... are automatically generated. |

## Return Value

Returns a FlowNode object.

## Examples

```python
import dataflow as df
pp1 = df.GraphProcessPoint(...)
flow_node = pp1.fnode(input_num=2, output_num=1)
```

## Constraints

None
