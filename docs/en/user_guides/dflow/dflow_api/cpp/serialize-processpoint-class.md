# Serialize (ProcessPoint Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:19:20.028Z pushedAt=2026-12-15T10:46:00.996Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

The serialization method of ProcessPoint. The function of this method is implemented by child classes of ProcessPoint.

## Prototype

```cpp
virtual void Serialize(ge::AscendString &str) const = 0
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| str | Output | String after ProcessPoint serialization. |

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
