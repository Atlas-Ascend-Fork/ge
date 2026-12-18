# FlowMsgQueue Constructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:38:34.089Z pushedAt=2026-12-15T10:46:01.053Z nl=2 -->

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

```python
__init__(self, flow_msg_queue: flowfunc_wrapper.FlowMsgQueue) -> None
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| flowfunc_wrapper.FlowMsgQueue | Input | FlowMsgQueue defined in the flowfunc_wrapper module. During actual execution, it is passed in by C++ code and mapped to a FlowMsgQueue object of flowfunc_wrapper through the pybind11 binding relationship. |

## Return Value

Returns an object of the FlowMsgQueue type.

## Exception Handling

None

## Constraints

Inherits the queue.Queue type of Python, but supports only five interfaces: get, get\_nowait, full, empty, and qsize.

In streaming input scenarios (where the flow func function takes a queue as its input parameter), DataFlow does not support data alignment or proactive exception reporting by UDFs.
