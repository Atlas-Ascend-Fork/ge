# per\_device\_tensor\_addrs

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:37:58.305Z pushedAt=2026-12-15T10:46:01.180Z nl=2 -->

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

Obtains the address of KvCache.

## Prototype

```python
@property
per_device_tensor_addrs() -> List[List[int]]
```

## Parameters

None

## Examples

```python
...
kv_cache = kv_cache_manager.allocate_cache(cache_desc, cache_keys)
# The two-layer List structure is designed for single-process multi-card. For single-process single-card, directly get the address of the first card
print(kv_cache.per_device_tensor_addrs[0])
```

## Return Value

In normal cases, the return type is the address of KVCache.

## Constraints

None
