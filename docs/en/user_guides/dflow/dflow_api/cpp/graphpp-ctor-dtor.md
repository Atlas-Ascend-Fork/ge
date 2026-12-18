# GraphPp Constructor and Destructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:10:49.616Z pushedAt=2026-12-15T10:46:00.973Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

The constructor and destructor of GraphPp. The constructor returns a GraphPp object.

## Prototype

```cpp
GraphPp(const char_t *pp_name, const GraphBuilder &builder)
~GraphPp() override
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| pp_name | Input | Name of the GraphPp, which must be unique across the entire graph. |
| builder | Input | Method for building the GE Graph: `std::function<ge::Graph()`><br>For details about building the GE Graph, see *Graph Mode Development Guide*. |

## Return Value

Returns a GraphPp object.

## Exception Handling

None.

## Constraints

None.
