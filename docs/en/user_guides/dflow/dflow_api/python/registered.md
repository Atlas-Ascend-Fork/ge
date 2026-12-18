# registered

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:51:49.957Z pushedAt=2026-12-15T10:46:01.089Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Checks whether a message type ID has been registered.

## Prototype

```python
registered(msg_type)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| msg_type | int | Type ID to be registered. |

## Return Value

Boolean value. **True** indicates that the type ID has been registered, and **False** indicates the opposite.

## Examples

```python
import dataflow as df
registered = df.msg_type_register.registered(1026)
```

## Constraints

None
