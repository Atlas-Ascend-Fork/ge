# get\_pass\_name

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:31:33.933Z pushedAt=2026-12-16T02:04:46.594Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Returns the name of the current **Pass**.

## Prototype

```python
get_pass_name() -> str
```

## Parameters

None

## Return Value

Returns the name of the current **Pass**, which is a string.

## Constraints

It can be used only within the current **run** call stack (or other synchronous callbacks defined by the engine). Do not save it to **self** for use by other threads.

## Examples

```python
from ge.passes import FusionBasePass, PassContext


class MyPass(FusionBasePass):
    def run(self, graph, context: PassContext):
        # Obtain the current pass name in run().
        name = context.get_pass_name()
        return True
```

For more usage examples, see [fusion pass examples](https://gitcode.com/cann/ge/tree/9.3.0/examples/fusion_pass).
