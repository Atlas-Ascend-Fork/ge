# SetBalanceScatter

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:20:01.088Z pushedAt=2026-12-15T10:46:00.998Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the balance scatter property of a node. A UDF with the balance scatter property can use balance options to set load-balanced output.

## Prototype

```cpp
FlowNode &SetBalanceScatter()
```

## Parameters

None.

## Return Value

Returns the FlowNode node with the properties set.

## Exception Handling

None.

## Constraints

Mutually exclusive with the [SetBalanceGather](SetBalanceGather.md) API.
