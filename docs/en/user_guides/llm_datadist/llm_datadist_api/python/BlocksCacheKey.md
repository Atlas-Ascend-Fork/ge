# BlocksCacheKey

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:30:46.526Z pushedAt=2026-12-15T10:46:01.159Z nl=2 -->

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

Constructs a BlocksCacheKey, which is typically used as a parameter type in the [allocate\_blocks\_cache](allocate_blocks_cache.md) and [pull\_blocks](pull_blocks.md) APIs of KvCacheManager.

## Prototype

```python
__init__(*args, **kwargs)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| prompt_cluster_id | int | ID of the remote cluster where the cache resides. Mandatory. |
| model_id | int | model_id associated with the cache. Defaults to 0. |

## Examples

```python
from llm_datadist import BlocksCacheKey
blocks_cache_key = BlocksCacheKey(0, 0)
```

## Return Value

Returns an instance of BlocksCacheKey in normal cases.

If the input data type is incorrect, a TypeError or ValueError exception is thrown.

## Constraints

None
