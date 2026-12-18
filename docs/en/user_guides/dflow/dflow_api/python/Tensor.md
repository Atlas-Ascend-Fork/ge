# Tensor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:57:42.461Z pushedAt=2026-12-15T10:46:01.106Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Constructor of Tensor.

## Prototype

```python
Tensor(data, *, tensor_desc: TensorDesc=None)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| data | Any | Data of the tensor, which can be a Python list or numpy. |
| tensor_desc | TensorDesc | Describes the tensor. When specified, if the dtype of the input data is inconsistent with the dtype of tensor_desc, the data is forcibly converted to the dtype of tensor_desc. If the shape of the input data is inconsistent with the shape of tensor_desc, an error is reported. |

## Return Value

None is returned in normal scenarios.

In abnormal scenarios, a DfException is thrown. You can catch the exception to obtain the error\_code and message in DfException to view the specific error code and error information. For details, see [DataFlow Error Codes](dataflow-error-code.md).

## Examples

```python
tensor = Tensor([1])
tensor = Tensor(numpy.array([1]))
tensor = Tensor([1], tensor_desc=TensorDesc(dataflow.DT_FLOAT, [1]))
```

## Constraints

None
