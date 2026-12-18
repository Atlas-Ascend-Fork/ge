# FlowGraphPp Constructor and Destructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:53:21.360Z pushedAt=2026-12-15T10:46:00.922Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

The FlowGraphPp constructor and destructor. The constructor returns a FlowGraphPp object.

## Prototype

```cpp
FlowGraphPp(const char_t *pp_name, const FlowGraphBuilder &builder)
~FlowGraphPp() override
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| pp_name | Input | Name of the FlowGraphPp, which must be unique across the entire graph. |
| builder | Input | Method for building the FlowGraph: std::function<FlowGraph()><br>For details about how to build the FlowGraph, see [FlowGraph Class](flowgraph-class.md). |

## Return Value

Returns a FlowGraphPp object.

## Exception Handling

None.

## Constraints

None.
