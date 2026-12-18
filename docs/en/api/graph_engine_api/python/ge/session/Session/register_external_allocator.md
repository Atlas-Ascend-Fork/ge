# register\_external\_allocator

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:32:43.104Z pushedAt=2026-12-16T02:04:46.596Z nl=2 -->

## Function Description

The user registers their own **Allocator** with **GE**, which is applicable to scenarios where the user's memory pool is used.

## Prototype

```python
register_external_allocator(stream: int, allocator: Allocator) -> None
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| **stream** | Input | Stream on which the Allocator is registered. |
| **allocator** | Input | User Allocator object, derived from [Allocator](../../allocator/Allocator/Allocator.md). |

## Return Value

None

## Constraints

- If **stream** is not an integer, **TypeError** is raised.
- If **allocator** is not an **Allocator** object, **TypeError** is raised.
- If registration fails, **RuntimeError** is raised.
- For the same stream, if this API is called multiple times, the last registration takes effect.
- For different streams, if the same **Allocator** is used, concurrent execution across multiple streams is not allowed. Before executing the next **Stream**, stream synchronization must be performed on the previous **Stream**.
- Before releasing the memory in the **Allocator** to the operating system, call the "[acl.rt.synchronize\_stream](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/README.md)" API to perform stream synchronization and ensure that the tasks in the **Stream** have been executed.
