# SetDataPos

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:21:28.559Z pushedAt=2026-12-15T10:46:01.002Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the position of the output data in the weight matrix.

## Prototype

```cpp
void SetDataPos(const std::vector<std::pair<int32_t, int32_t>> &dataPos) = 0
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dataPos | Input | Position of the output data in the weight matrix. |

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
