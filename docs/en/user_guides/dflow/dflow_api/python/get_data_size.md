# get\_data\_size

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:42:18.575Z pushedAt=2026-12-15T10:46:01.063Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the data size of a Tensor.

## Prototype

```python
get_data_size(self) -> int
```

## Parameters

None

## Return Value

Returns the data size of the Tensor.

## Exception Handling

None

## Constraints

Modifying the returned TensorDesc information does not affect the existing TensorDesc information in the Tensor object.
