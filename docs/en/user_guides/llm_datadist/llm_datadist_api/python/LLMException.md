# LLMException

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:37:22.053Z pushedAt=2026-12-15T10:46:01.178Z nl=2 -->

When calling the LLMDataDist APIs, the LLMException exception may be thrown in abnormal scenarios. Currently, this class has only one API status\_code.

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

Obtains the error-code of the exception. For the error-code list, see [LLMStatusCode](LLMStatusCode.md).

## Prototype

```python
status_code()
```

## Parameters

None

## Examples

```python
from llm_datadist import *
...
cache_keys = [CacheKey(1, req_id=1), CacheKey(1, req_id=2)]
try:
    kv_cache_manager.pull_cache(cache_keys[0], cache, 0)
except LLMException as exe:
    print(exe.status_code)
```

## Return Value

Returns the error-code.

## Constraints

None
