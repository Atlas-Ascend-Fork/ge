# synchronize

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:40:10.939Z pushedAt=2026-12-15T10:46:01.185Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 inference products: Supported
<!-- end id2 -->
<!-- npu="910b" id3 -->
- Atlas A2 training products: Not supported
<!-- end id3 -->

## Function Description

Waits for all layers to complete transfer and obtains the overall execution result.

## Prototype

```python
synchronize(timeout_in_millis: Optional[int] = None) -> LLMStatusCode
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| timeout_in_millis | Optional[int] | Timeout for waiting, in milliseconds. The default value is None, indicating no timeout. |

## Examples

```python
ret = cache_task.synchronize()
```

## Return Value

Under normal circumstances, [LLMStatusCode](LLMStatusCode.md) is returned.

If the input data type is incorrect, a TypeError or ValueError exception is thrown.

## Constraints

None
