# FlowMsgQueue Constructor and Destructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:54:09.961Z pushedAt=2026-12-15T10:46:00.925Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

FlowMsgQueue constructor and destructor.

## Prototype

```cpp
FlowMsgQueue() = default
~FlowMsgQueue() = default
```

## Parameters

None.

## Return Value

None.

## Exception Handling

None.

## Constraints

In streaming input scenarios (where the flow func function takes a queue as its input parameter), the framework does not support data alignment or proactive exception reporting by UDFs.
