# dataflow.get\_running\_instance\_id

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:33:39.037Z pushedAt=2026-12-15T10:46:01.039Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the running instance ID of the current UDF during UDF execution. The information comes from the logic\_device\_list configuration in data\_flow\_deploy\_info.json.

## Prototype

```python
get_running_instance_id()
```

## Parameters

None

## Return Value

Returns the running instance ID of the current UDF. The data type is int.

## Examples

```python
import dataflow as df

@df.pyflow
def func():
    print('running instance_id = ', df.get_running_instance_id())
    return a + b
```

## Constraints

This function must be used together with the pyflow decorator.
