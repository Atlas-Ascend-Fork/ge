# get\_attr\_tensor\_dtype

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:42:11.336Z pushedAt=2026-12-15T10:46:01.062Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the attribute value of the numpy dtype type with the specified name.

## Prototype

```python
get_attr_tensor_dtype(self, name: str) -> Tuple[int,  numpy.dtype]
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Attribute name. |

## Return Value

Obtains the return code and the attribute value of the numpy dtype type.

- If the attribute exists, the first element in the returned tuple is FLOW\_FUNC\_SUCCESS, and the second element is the attribute value of the numpy dtype type.
- If the attribute does not exist, the tuple contains only the error code.

## Exception Handling

None.

## Constraints

None
