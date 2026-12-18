# deserialize\_from\_file

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:35:50.004Z pushedAt=2026-12-15T10:46:01.045Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Deserializes a serialized pickle file to restore a Python object.

## Prototype

```python
deserialize_from_file(pkl_file, work_path=None)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| pkl_file | str | Path of the serialized pickle file. |
| work_path | str | Working path used during serialization. |

## Return Value

Python object restored through deserialization.

## Examples

```python
import dataflow as df
obj = df.msg_type_register.deserialize_from_file('file1')
```

## Constraints

None
