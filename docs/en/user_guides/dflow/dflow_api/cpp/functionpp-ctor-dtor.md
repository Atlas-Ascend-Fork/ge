# FunctionPp Constructor and Destructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:54:38.356Z pushedAt=2026-12-15T10:46:00.927Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Constructor and destructor of FunctionPp. The constructor returns a FunctionPp object.

## Prototype

```cpp
FunctionPp(const char_t *pp_name)
~FunctionPp() override
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| pp_name | Input | Name of the FunctionPp, which must be globally unique. |

## Return Value

Returns a FunctionPp object.

## Exception Handling

None.

## Constraints

None.
