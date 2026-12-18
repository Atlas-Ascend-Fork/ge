# DeallocateCache

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:25:41.261Z pushedAt=2026-12-15T10:46:01.147Z nl=2 -->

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

Releases the cache.

## Prototype

```cpp
Status DeallocateCache(int64_t cache_id)
```

## Parameters

| Parameter | Input/Output | Value Description |
| --- | --- | --- |
| cache_id | Input | ID of the cache. |

## Examples

```cpp
Status ret = llm_datadist.DeallocateCache(cache.cache_id);
```

## Return Value

- LLM\_SUCCESS: Success
- Others: Failure

## Constraints

Before calling this API, call [Initialize](Initialize.md) to complete initialization.
