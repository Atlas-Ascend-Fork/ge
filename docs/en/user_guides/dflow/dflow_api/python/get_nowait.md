# get\_nowait

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:45:13.680Z pushedAt=2026-12-15T10:46:01.071Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains an element from the queue without waiting, which is functionally equivalent to get\(block=False\).

## Prototype

```python
get_nowait(self)
```

## Parameters

None

## Return Value

The data object of the corresponding type in MsgType.

## Exception Handling

Throws the queue.Empty exception when the queue is empty.

## Constraints

None
