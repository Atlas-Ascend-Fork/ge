# GetAttr (MetaContext Class, Obtaining Attribute Values)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:55:06.726Z pushedAt=2026-12-15T10:46:00.927Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the corresponding attribute value based on the attribute name. This function is called by [Init (MetaFlowFunc class)](init-metaflowfunc-class.md).

## Prototype

```cpp
int32_t GetAttr(const char *attrName, T &value) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| attrName | Input | Attribute name. |
| value | Output | Attribute value. |

## Return Value

- 0: SUCCESS.
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

None.

## Constraints

None.
