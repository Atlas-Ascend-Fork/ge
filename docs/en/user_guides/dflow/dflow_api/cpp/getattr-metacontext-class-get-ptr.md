# GetAttr (MetaContext Class, Obtaining a Pointer)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:55:11.208Z pushedAt=2026-12-15T10:46:00.928Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains a pointer to the AttrValue type by attribute name. This function is called by [Init (MetaFlowFunc Class)](init-metaflowfunc-class.md).

## Prototype

```cpp
std::shared_ptr<const AttrValue> GetAttr(const char  *attrName) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| attrname | Input | Attribute name. |

## Return Value

Pointer to the obtained AttrValue object.

## Exception Handling

None.

## Constraints

None.
