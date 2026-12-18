# AllocEmptyDataMsg (FlowBufferFactory Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:43:56.692Z pushedAt=2026-12-15T10:46:00.897Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Allocates a message of the MsgType type for empty data.

## Prototype

```cpp
FlowMsgPtr AllocEmptyDataMsg(MsgType type)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| type | Input | Message type for which empty data is to be applied. |

## Return Value

Pointer to the applied FlowMsg.

## Exception Handling

If the FlowMsg pointer cannot be obtained, NULL is returned.

## Constraints

None.
