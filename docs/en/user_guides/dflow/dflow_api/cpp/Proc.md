# Proc

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:15:46.548Z pushedAt=2026-12-15T10:46:00.985Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

A user-defined flow func handler function.

## Prototype

```cpp
int32_t Proc(const std::vector<std::shared_ptr<FlowMsg>> &inputMsgs)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| inputMsgs | Input | List of input parameters of the operator. |

## Return Value

- 0: SUCCESS.
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

If an unrecoverable exception occurs, ERROR is returned. In other cases, call SetRetCode to set the error code of the output tensor. If SUCCESS is returned, scheduling is terminated.

## Constraints

None.
