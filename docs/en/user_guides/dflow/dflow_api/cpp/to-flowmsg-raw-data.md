# ToFlowMsg (Raw Data)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:28:35.682Z pushedAt=2026-12-15T10:46:01.024Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Converts the input raw data into a FlowMsg that carries the raw data.

## Prototype

```cpp
FlowMsgPtr ToFlowMsg(const RawData &raw_data)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| raw_data | Input | RawData object. |

## Return Value

Pointer to the converted FlowMsg.

## Exception Handling

Returns NULL if the conversion fails.

## Constraints

None.
