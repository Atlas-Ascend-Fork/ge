# SetUserData (DataFlowInfo Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:27:46.377Z pushedAt=2026-12-15T10:46:01.022Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets user information.

## Prototype

```cpp
Status SetUserData(const void *data, size_t size, size_t offset = 0U)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| data | Input | Pointer to the user data. |
| size | Input | Length of the user data. Value range: (0, 64]. |
| offset | Input | Offset of the user data, which must meet the following constraints.<br>[0, 64), size + offset <= 64 |

## Return Value

- 0: SUCCESS.
- other: FAILED.

## Exception Handling

None.

## Constraints

None.
