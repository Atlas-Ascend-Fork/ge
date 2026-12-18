# SetFlowFlags (DataFlowInfo Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:22:21.105Z pushedAt=2026-12-15T10:46:01.005Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the flags in the data.

## Prototype

```cpp
void SetFlowFlags(const uint32_t flow_flags)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| flow_flags | Input | Flags in the message header.<br>flags can take the following enumeration values:<br>enum class FlowFlag : uint32_t {<br>   FLOW_FLAG_EOS = (1U << 0U),  // End-of-stream flag<br>   FLOW_FLAG_SEG = (1U << 1U)  // Segment flag for non-contiguous data<br>}; |

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
