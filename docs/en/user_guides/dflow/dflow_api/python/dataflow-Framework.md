# dataflow.Framework

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:33:12.704Z pushedAt=2026-12-15T10:46:01.037Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the framework type of the original network model.

## Prototype

Not involved

## Parameters

The enumeration values are as follows:

- Framework.TENSORFLOW
- Framework.ONNX
- Framework.MINDSPORE

## Return Value

None

## Examples

```python
import dataflow as df
framework = df.Framework.TENSORFLOW
pp1 = df.GraphProcessPoint(framework,...)
```

## Constraints

None
