# aclopSetAttrBool

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:23:12.533Z pushedAt=2026-12-16T02:04:46.449Z nl=2 -->

## Applicable Products

<!-- npu="950" id85 -->
- Ascend 950PR&950DT products: Supported
<!-- end id85 -->
<!-- npu="A3" id86 -->
- Atlas A3 products: Supported
<!-- end id86 -->
<!-- npu="910b" id87 -->
- Atlas A2 products: Supported
<!-- end id87 -->
<!-- npu="310b" id88 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id88 -->
<!-- npu="310p" id89 -->
- Atlas inference products: Supported
<!-- end id89 -->
<!-- npu="910" id90 -->
- Atlas training products: Supported
<!-- end id90 -->

<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclopSetAttrBool_res.md#id1 -->

## Function Description

Sets the attribute value of a bool scalar.

## Prototype

```c
aclError aclopSetAttrBool(aclopAttr *attr, const char *attrName, uint8_t attrValue)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| attr | Output | Pointer to the aclopAttr type.<br>Call the [aclopCreateAttr](aclopCreateAttr.md) API in advance to create the aclopAttr type. |
| attrName | Input | Pointer to the attribute name. |
| attrValue | Input | Attribute value. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
