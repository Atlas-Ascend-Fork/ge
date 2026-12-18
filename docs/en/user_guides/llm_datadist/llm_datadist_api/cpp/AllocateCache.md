# AllocateCache

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:23:56.729Z pushedAt=2026-12-15T10:46:01.145Z nl=2 -->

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

Allocates a cache.

## Prototype

```cpp
Status AllocateCache(const CacheDesc &cache_desc, Cache &cache)
```

## Parameters

| Parameter | Input/Output | Value Description |
| --- | --- | --- |
| cache_desc | Input | Description of the Cache. |
| cache | Output | Cache allocated. It is valid only when this API returns LLM_SUCCESS. |

## Examples

```cpp
CacheDesc kv_desc{};
kv_desc.num_tensors = 80;
kv_desc.data_type = DT_FLOAT16;
kv_desc.shape = {1, 256};
Cache cache;
Status ret = llm_datadist.AllocateCache(kv_desc, cache);
```

## Return Value

- LLM\_SUCCESS: Success
- LLM\_PARAM\_INVALID: Parameter error
- LLM\_DEVICE\_OUT\_OF\_MEMORY: Device memory is insufficient
- Others: Failure

## Constraints

Before calling this API, call [Initialize](Initialize.md) to complete initialization.

This API takes effect only when placement in the parameter cache\_desc is CachePlacement::kDevice. For details about Cache, see [CacheDesc](CacheDesc.md).
