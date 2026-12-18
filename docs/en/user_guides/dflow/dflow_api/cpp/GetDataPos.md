# GetDataPos

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:56:55.702Z pushedAt=2026-12-15T10:46:00.933Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the position of the output data in the weight matrix.

## Prototype

```cpp
const std::vector<std::pair<int32_t, int32_t>> &GetDataPos() const = 0
```

## Parameters

None.

## Return Value

Position of the output data in the weight matrix. The first value in the pair indicates the corresponding row number, and the second value indicates the corresponding column number.

## Exception Handling

None.

## Constraints

None.
