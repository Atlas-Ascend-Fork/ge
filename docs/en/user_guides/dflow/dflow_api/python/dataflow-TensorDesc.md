# dataflow.TensorDesc

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:34:04.507Z pushedAt=2026-12-15T10:46:01.040Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Describes a Tensor.

## Prototype

```python
TensorDesc(dtype: DType, shape: Union[List[int], Tuple[int]])
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| dtype | DType | Describes the data type of the [Tensor](dataflow-Tensor.md). |
| shape | Union[List[int], Tuple[int]] | Describes the shape of the Tensor. Each element in the shape must be a value greater than or equal to 0. |

## Return Value

None is returned in normal scenarios.

In abnormal scenarios, a DfException is thrown. You can catch the exception to obtain the error\_code and message in DfException to view the specific error code and error information. For details, see [DataFlow Error Codes](dataflow-error-code.md).

## Examples

```python
tensor_desc = TensorDesc(DT_FLOAT, [1,2])
```

## Constraints

None
