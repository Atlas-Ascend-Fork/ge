# AllocEmptyDataMsg (MetaContext Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:44:05.844Z pushedAt=2026-12-15T10:46:00.898Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Requests a message of the MsgType type for empty data. This function is called by [Proc](Proc.md).

## Prototype

```cpp
std::shared_ptr<FlowMsg> AllocEmptyDataMsg(MsgType msgType)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| msgType | Input | Message type for which empty data is to be applied. |

## Return Value

- 0: SUCCESS.
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

None.

## Constraints

None.
