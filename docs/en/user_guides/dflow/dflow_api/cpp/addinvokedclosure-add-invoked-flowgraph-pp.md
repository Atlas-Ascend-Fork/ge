# AddInvokedClosure \(Adding FlowGraphPp to Be Called\)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:42:17.610Z pushedAt=2026-12-15T10:46:00.894Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Adds a FlowGraphPp that invokes a FunctionPp, and returns the added FunctionPp.

## Prototype

```cpp
FunctionPp &AddInvokedClosure(const char_t *name, const FlowGraphPp &graph_pp)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Unique identifier of the invoked FlowGraphPp, which must be unique across the entire graph. |
| graph_pp | Input | FlowGraphPp to be invoked. |

## Return Value

Returns the configured FunctionPp.

## Exception Handling

None.

## Constraints

None.
