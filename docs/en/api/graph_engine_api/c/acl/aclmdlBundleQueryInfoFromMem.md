# aclmdlBundleQueryInfoFromMem

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:05:20.549Z pushedAt=2026-12-16T02:04:46.380Z nl=2 -->

## Applicable Products

<!-- npu="950" id1098 -->
- Ascend 950PR&950DT products: Supported
<!-- end id1098 -->
<!-- npu="A3" id1099 -->
- Atlas A3 products: Supported
<!-- end id1099 -->
<!-- npu="910b" id1100 -->
- Atlas A2 products: Supported
<!-- end id1100 -->
<!-- npu="310b" id1101 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id1101 -->
<!-- npu="310p" id1102 -->
- Atlas inference products: Supported
<!-- end id1102 -->
<!-- npu="910" id1103 -->
- Atlas training products: Supported
<!-- end id1103 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlBundleQueryInfoFromMem_res.md#id1 -->

## Function Description

During om/om2 model execution, if variables need to be dynamically updated, you can call this API to obtain model description information from memory.

## Prototype

```c
aclError aclmdlBundleQueryInfoFromMem(const void *model, size_t modelSize, aclmdlBundleQueryInfo *queryInfo)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| model | Input | Pointer to the memory address where the model data is stored.<br>The model file here is built based on the graph building API. Call aclgrphBundleBuildModel to compile the model, call aclgrphBundleSaveModel to save the model, and then read the saved om/om2 model file into memory by yourself. For details about the graph building API, see [aclgrphBundleBuildModel](../../cpp/ge/aclgrphBundleBuildModel.md). |
| modelSize | Input | Length of the model data in memory, in bytes. |
| queryInfo | Output | Data of the aclmdlBundleQueryInfo type. Call [aclmdlBundleCreateQueryInfo](aclmdlBundleCreateQueryInfo.md) in advance to create it. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).

## Constraints

<!-- npu="950,A3,910b,910,310p,310b" id1 -->
In Ascend EP mode, allocate memory on the Host for the model parameter.
<!-- end id1 -->

<!-- npu="310b" id2 -->
In Ascend RC mode, allocate memory on the Device for the model parameter.
<!-- end id2 -->

<!-- npu="310p" id3 -->
In Control CPU open mode, allocate memory on the Device for the model parameter.
<!-- end id3 -->

<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlBundleQueryInfoFromMem_res.md#id2 -->
