# Relational Operator Overloading

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:15:19.114Z pushedAt=2026-12-15T10:46:00.984Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

For scenarios where the sizes of AscendString objects are compared (for example, sorting keys in a map data structure), the following relational operators are overloaded.

## Prototype

```cpp
bool operator<(const AscendString &d) const
bool operator>(const AscendString &d) const
bool operator<=(const AscendString &d) const
bool operator>=(const AscendString &d) const
bool operator==(const AscendString &d) const
bool operator!=(const AscendString &d) const
```

## Parameters

None.

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
