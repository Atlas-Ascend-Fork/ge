# get\_deserialize\_func

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:42:44.310Z pushedAt=2026-12-15T10:46:01.064Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the registered deserialization function based on the message type ID.

## Prototype

```python
get_deserialize_func(msg_type)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| msg_type | int | Type ID to be registered. |

## Return Value

Registered deserialization function. If no function is registered, None is returned.

## Examples

```python
import dataflow as df
deserialize_func = df.msg_type_register.get_deserialize_func(1026)
```

## Constraints

None
