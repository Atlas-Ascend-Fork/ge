# get\_attr\_float

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:40:43.271Z pushedAt=2026-12-15T10:46:01.058Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the value of the float-type attribute with the specified name.

## Prototype

```python
get_attr_float(self, name: str) -> Tuple[int, float]
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Attribute name. |

## Return Value

Obtains the return code and the float-type attribute value.

- If the attribute exists, the first element in the returned Tuple is FLOW\_FUNC\_SUCCESS, and the second element is the float-type attribute value.
- If the attribute does not exist, the tuple contains only the error code.

## Exception Handling

None

## Constraints

None
