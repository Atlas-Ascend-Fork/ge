# GetProcessPointType

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:02:52.654Z pushedAt=2026-12-15T10:46:00.950Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the type of a ProcessPoint.

## Prototype

```cpp
ProcessPointType GetProcessPointType() const
```

## Parameters

None

## Return Value

Returns the type of a ProcessPoint. The type values are as follows:

```cpp
enum class ProcessPointType {
FUNCTION = 0,
GRAPH = 1,
INNER = 2,
FLOW_GRAPH = 3,
INVALID = 4,
};
```

## Exception Handling

None.

## Constraints

None.
