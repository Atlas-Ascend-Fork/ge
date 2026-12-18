# dataflow.finalize

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:31:59.504Z pushedAt=2026-12-15T10:46:01.034Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Releases the resources initialized by dataflow.

## Prototype

```python
finalize()
```

## Parameters

None

## Return Value

None

## Examples

```python
import dataflow as df
# Initialize.
df.init(...)
# dataflow processing logic
# Release resources.
df.finalize()
```

## Constraints

None
