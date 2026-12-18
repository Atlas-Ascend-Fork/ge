# Dequeue

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:50:15.461Z pushedAt=2026-12-15T10:46:00.914Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the balanced distribution affinity.

## Prototype

```cpp
virtual int32_t Dequeue(std::shared_ptr<FlowMsg> &flowMsg, int32_t timeout = -1) = 0
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| flowMsg | Output | FlowMsg dequeued. |
| timeout | Input | Dequeue timeout in ms. The default value is -1, which means the current thread keeps blocking until an element is available in the queue. |

## Return Value

- 0: SUCCESS
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

None.

## Constraints

None.
