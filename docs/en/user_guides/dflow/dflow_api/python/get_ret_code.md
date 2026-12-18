# get\_ret\_code

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:45:46.596Z pushedAt=2026-12-15T10:46:01.073Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the error code in the input FlowMsg message.

## Prototype

```python
get_ret_code() -> int
```

## Parameters

None

## Return Value

Returns the error code in the FlowMsg message. 0 indicates success, and a non-zero value indicates an error.

## Exception Handling

None

## Constraints

None
