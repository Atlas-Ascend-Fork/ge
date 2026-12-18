# get\_option\_value

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:31:20.967Z pushedAt=2026-12-16T02:04:46.594Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Returns the string value of the compilation option corresponding to **key**.

## Prototype

```python
get_option_value(key: str) -> str
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| key | Input | Compilation option key name, of string type. |

## Return Value

Returns the compilation option string value corresponding to **key**.

## Constraints

- **key** must exist and be readable; otherwise, a **RuntimeError** is thrown.
- It can only be used within the current run call stack.

## Examples

```python
from ge.passes import FusionBasePass, PassContext


class MyPass(FusionBasePass):
    def run(self, graph, context: PassContext):
        # Read the compilation option in run().
        opt = context.get_option_value("some.option.key")
        return True
```

For more usage, see the [fusion pass example](https://gitcode.com/cann/ge/tree/9.3.0/examples/fusion_pass).
