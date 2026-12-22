# ge\_finalize

<!-- md-trans-meta sourceCommit=5f639ce5c040cc9acb4c51426dd643c1cfc70c83 translatedAt=2026-11-17T02:39:44.116Z pushedAt=2026-11-18T02:41:08.862Z nl=2 -->

## Description

Finalizes GE and releases all resources.

## Prototype

```python
ge_finalize() -> int
```

## Parameters

None

## Return Value

\(int\) Returns the finalization result, where 0 indicates success.

## Constraints

- After [GeApi.ge\_initialize](ge_initialize.md) succeeds, explicitly call this API to release resources once all GE work, including asynchronous tasks, has finished and before the Python interpreter shuts down.
- Call this API as part of application cleanup. Avoid relying on `__del__` to release resources during interpreter shutdown.
- If finalization fails, **RuntimeError** is thrown.
