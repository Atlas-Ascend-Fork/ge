# LLMClusterInfo-constructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:36:38.062Z pushedAt=2026-12-15T10:46:01.176Z nl=2 -->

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

Constructs LLMClusterInfo, which is used as the parameter type of the [link\_clusters](link_clusters.md) and [unlink\_clusters](unlink_clusters.md) APIs.

## Prototype

```python
__init__()
```

## Parameters

None

## Examples

```python
from llm_datadist import LLMClusterInfo
llm_cluster = LLMClusterInfo()
```

## Return Value

Returns an instance of LLMClusterInfo.

## Constraints

None
