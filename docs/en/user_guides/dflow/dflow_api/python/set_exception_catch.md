# set\_exception\_catch

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:54:36.355Z pushedAt=2026-12-15T10:46:01.097Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets whether the user exception capture function is enabled.

## Prototype

```python
set_exception_catch(self, enable_exception_catch: bool = False)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| enable_exception_catch | bool | Whether to enable the user exception capture function. The value can be:<br><br>  - True: Yes, enable the exception function.<br>  - False: No, disable the exception function.<br><br>Default value: False. |

## Return Value

None.

## Examples

```python
import dataflow as df
graph = df.FlowGraph(...)
graph.enable_exception_catch(True)
```

## Constraints

When enabling the exception function, you must also use the [set\_inputs\_align\_attrs](set_inputs_align_attrs.md) API to enable the data alignment function; otherwise, a compilation error occurs.
