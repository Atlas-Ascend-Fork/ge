# reshape

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:51:57.153Z pushedAt=2026-12-15T10:46:01.090Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Performs a reshape operation on the Tensor without changing its content.

## Prototype

```python
def reshape(self, shape: Union[List[int], Tuple[int]])
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| shape | Input | Target shape to be changed to.<br>The number of elements in shape must be the same as that in the original shape. |

## Return Value

- 0: SUCCESS
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

None

## Constraints

If a reshape operation is performed on the input, it may affect the normal execution of other nodes that use this input.
