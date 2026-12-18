# TensorDesc-constructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:40:37.118Z pushedAt=2026-12-15T10:46:01.187Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 inference products: Supported
<!-- end id2 -->
<!-- npu="910b" id3 -->
- Atlas A2 training products: Not supported
<!-- end id3 -->

## Function Description

Constructs a TensorDesc.

## Prototype

```python
__init__(dtype: DataType, shape: Union[List[int], Tuple[int]])
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| dtype | [DataType](DataType.md) | Indicates the data type of the tensor. |
| shape | Union[List[int], Tuple[int]] | Indicates the description of the tensor shape. |

## Return Value

Returns a TensorDesc instance under normal conditions.

If the input data type is incorrect, a TypeError or ValueError exception is thrown.

## Examples

```python
from llm_datadist import TensorDesc, DataType
tensor_desc = TensorDesc(DataType.DT_FLOAT, [1,2])
```

## Constraints

None
