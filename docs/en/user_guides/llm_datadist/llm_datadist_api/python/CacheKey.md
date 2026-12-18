# CacheKey

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:31:35.153Z pushedAt=2026-12-15T10:46:01.161Z nl=2 -->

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

Constructs a CacheKey, which is typically used as the parameter type in the [allocate\_cache](allocate_cache.md) and [pull\_cache](pull_cache.md) APIs of KvCacheManager.

## Prototype

```python
__init__(*args, **kwargs)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| prompt_cluster_id | int | ID of the remote cluster where the cache resides. Mandatory. |
| req_id | int | req_id associated with the cache. Mandatory. |
| model_id | int | model_id associated with the cache. Defaults to 0. |
| prefix_id | int | Common prefix ID associated with the cache. Defaults to 2^64 - 1. |

## Examples

```python
from llm_datadist import CacheKey
cache_key = CacheKey(0, 1, 0)
```

## Return Value

Returns a CacheKey instance under normal conditions.

If the input data type is incorrect, a TypeError or ValueError exception is thrown.

## Constraints

None
