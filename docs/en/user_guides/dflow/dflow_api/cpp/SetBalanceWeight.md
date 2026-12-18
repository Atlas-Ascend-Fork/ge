# SetBalanceWeight

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:20:16.955Z pushedAt=2026-12-15T10:46:00.999Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets balanced distribution weight information.

## Prototype

```cpp
void SetBalanceWeight(const BalanceWeight &balanceWeight) = 0
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| balanceWeight | Input | Balanced distribution weight information.<br>struct BalanceWeight {<br>int32_t rowNum = 0;  // Number of rows in the weight matrix<br>int32_t colNum = 0;  // Number of columns in the weight matrix<br>const int32_t *matrix = nullptr;  // Weight matrix, an array with rowNum rows and colNum columns. If the value is null, it indicates a matrix whose values are all 1.<br>}; |

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
