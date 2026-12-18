# GetInvokedClosures

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:00:45.333Z pushedAt=2026-12-15T10:46:00.944Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the GraphPp invoked by FunctionPp.

## Prototype

```cpp
const std::map<const std::string, const GraphPp> &GetInvokedClosures() const
```

## Parameters

None

## Return Value

Returns the map of <name, graph\_pp\>** set by [AddInvokedClosure](addinvokedclosure-add-invoked-graph-pp.md).

## Exception Handling

None.

## Constraints

None.
