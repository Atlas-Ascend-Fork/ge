# GetGraphBuilder (FlowGraphPp Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:59:50.581Z pushedAt=2026-12-15T10:46:00.942Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the function for creating a Graph in FlowGraphPp.

## Prototype

```cpp
GraphBuilder GetGraphBuilder() const
```

## Parameters

None

## Return Value

Function for creating a Graph. The function prototype is as follows.

```cpp
std::function<ge::Graph()>
```

## Exception Handling

None.

## Constraints

None.
