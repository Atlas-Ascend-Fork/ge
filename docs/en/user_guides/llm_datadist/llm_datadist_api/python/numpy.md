# numpy

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:37:46.190Z pushedAt=2026-12-15T10:46:01.179Z nl=2 -->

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

Obtains the numpy data of a Tensor.

## Prototype

```python
numpy(copy=False)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| copy | bool | The value can be False or True.<br>The default value is False, indicating that the data is converted from a Tensor to a numpy.ndarray without being copied. If the value is True, the data needs to be copied.<br>If the Tensor contains string data, set this parameter to True. Otherwise, an exception is thrown. |

## Examples

```python
tensor = Tensor(numpy.array([1]))
np_arr = tensor.numpy()
```

## Return Value

Returns a numpy.array.

## Constraints

None
