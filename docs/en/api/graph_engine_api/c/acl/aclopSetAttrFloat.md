# aclopSetAttrFloat

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:23:35.105Z pushedAt=2026-12-16T02:04:46.451Z nl=2 -->

## Applicable Products

<!-- npu="950" id218 -->
- Ascend 950PR&950DT products: Supported
<!-- end id218 -->
<!-- npu="A3" id219 -->
- Atlas A3 products: Supported
<!-- end id219 -->
<!-- npu="910b" id220 -->
- Atlas A2 products: Supported
<!-- end id220 -->
<!-- npu="310b" id221 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id221 -->
<!-- npu="310p" id222 -->
- Atlas inference products: Supported
<!-- end id222 -->
<!-- npu="910" id223 -->
- Atlas training products: Supported
<!-- end id223 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclopSetAttrFloat_res.md#id1 -->

## Function Description

Sets the attribute value of a float scalar.

## Prototype

```c
aclError aclopSetAttrFloat(aclopAttr *attr, const char *attrName, float attrValue)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| attr | Output | Pointer to the aclopAttr type.<br>Call the [aclopCreateAttr](aclopCreateAttr.md) API in advance to create the aclopAttr type. |
| attrName | Input | Pointer to the attribute name. |
| attrValue | Input | Attribute value. |

## Return Value

Returns 0 on success; otherwise, returns a failure value.
