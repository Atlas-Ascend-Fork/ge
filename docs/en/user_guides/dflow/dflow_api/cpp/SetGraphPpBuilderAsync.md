# SetGraphPpBuilderAsync

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:23:10.916Z pushedAt=2026-12-15T10:46:01.007Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets whether the Builder of GraphPp in a FlowGraph is executed asynchronously.

## Prototype

```cpp
void SetGraphPpBuilderAsync(bool graphpp_builder_async)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graphpp_builder_async | Input | Whether the Builder of GraphPp in the FlowGraph is executed asynchronously. The value can be:<br><br>  - true: yes<br>  - false: no<br><br>Default value: false |

## Return Value

None

## Exception Handling

None.

## Constraints

None.
