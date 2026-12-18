# get\_attr\_int

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:41:18.750Z pushedAt=2026-12-15T10:46:01.060Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the int-type attribute value with the specified name.

## Prototype

```python
get_attr_int(self, name: str) -> Tuple[int, int]
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Attribute name. |

## Return Value

Obtains the return code and the int-type attribute value.

- If the attribute exists, the first element in the returned Tuple is FLOW\_FUNC\_SUCCESS, and the second element is the int-type attribute value.
- If the attribute does not exist, the tuple contains only the error code.

## Exception Handling

None

## Constraints

None
