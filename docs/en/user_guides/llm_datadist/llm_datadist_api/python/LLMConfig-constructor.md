# LLMConfig-constructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:36:52.301Z pushedAt=2026-12-15T10:46:01.176Z nl=2 -->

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

Constructs an LLMConfig. Calling the [init](init.md) API requires a configuration dictionary. To simplify configuration, you can use this class to construct the configuration dictionary.

## Prototype

```python
__init__()
```

## Parameters

None

## Examples

```python
from llm_datadist import LLMConfig
llm_config = LLMConfig()
```

## Return Value

Returns an instance of LLMConfig.

## Constraints

None
