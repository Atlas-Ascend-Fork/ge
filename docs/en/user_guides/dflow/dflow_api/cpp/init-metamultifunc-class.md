# Init (MetaMultiFunc Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:11:35.487Z pushedAt=2026-12-15T10:46:00.976Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Initialization function of a user-defined flow func.

## Prototype

```cpp
int32_t Init(const std::shared_ptr<MetaParams> &params)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| MetaParams | Input | Parameter information used by the multi-func processing function. |

## Return Value

- 0: SUCCESS.
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

None.

## Constraints

None.
