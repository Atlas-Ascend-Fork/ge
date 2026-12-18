# aclSetTensorDynamicInput

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:25:50.882Z pushedAt=2026-12-16T02:04:46.467Z nl=2 -->

## Applicable Products

<!-- npu="950" id22 -->
- Ascend 950PR&950DT products: Supported
<!-- end id22 -->
<!-- npu="A3" id23 -->
- Atlas A3 products: Supported
<!-- end id23 -->
<!-- npu="910b" id24 -->
- Atlas A2 products: Supported
<!-- end id24 -->
<!-- npu="310b" id25 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id25 -->
<!-- npu="310p" id26 -->
- Atlas inference products: Supported
<!-- end id26 -->
<!-- npu="910" id27 -->
- Atlas training products: Supported
<!-- end id27 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclSetTensorDynamicInput_res.md#id1 -->

## Function Description

After the tensor description is created by calling the [aclCreateTensorDesc](aclCreateTensorDesc.md) API, the **aclSetTensorDynamicInput** API can be used to set the group identifier for multiple dynamic inputs. For example, an operator includes dynamic input **x** and required input **y**, where there are multiple dynamic inputs. Call **aclSetTensorDynamicInput** to set **dynamicInputName** to **x**. The API internally indexes the corresponding multiple dynamic inputs based on **dynamicInputName** to achieve grouping.

## Prototype

```c
aclError aclSetTensorDynamicInput(aclTensorDesc *desc, const char *dynamicInputName)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| desc | Output | Pointer to the aclTensorDesc type.<br>Call [aclCreateTensorDesc](aclCreateTensorDesc.md) in advance to create the aclTensorDesc type. |
| dynamicInputName | Input | Pointer to the dynamic input group identifier in desc. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
