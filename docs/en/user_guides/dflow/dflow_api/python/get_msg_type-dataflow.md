# get\_msg\_type (dataflow)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:44:28.559Z pushedAt=2026-12-15T10:46:01.069Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the registered message type ID based on the type definition.

## Prototype

```python
get_msg_type(clz)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| clz | Type definition | Type definition, for example, int, str, or a custom class. |

## Return Value

Registered message type ID. Returns None if the type has not been registered.

## Examples

```python
import dataflow as df
class TestClass():
    def __init__(self, name, val):
        self.name = name
        self.val = val
msg_type = df.msg_type_register.get_msg_type(TestClass)
```

## Constraints

None
