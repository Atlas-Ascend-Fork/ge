# aclmdlBundleUnload

<!-- md-trans-meta sourceCommit=fd210281b1a61df8dbc1e1ec5cd79581250ec8e3 translatedAt=2026-12-07T06:05:37.471Z pushedAt=2026-12-16T02:04:46.382Z nl=2 -->

## Applicable Products

<!-- npu="950" id839 -->
- Ascend 950PR&950DT products: Supported
<!-- end id839 -->
<!-- npu="A3" id840 -->
- Atlas A3 products: Supported
<!-- end id840 -->
<!-- npu="910b" id841 -->
- Atlas A2 products: Supported
<!-- end id841 -->
<!-- npu="310b" id842 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id842 -->
<!-- npu="310p" id843 -->
- Atlas inference products: Supported
<!-- end id843 -->
<!-- npu="910" id844 -->
- Atlas training products: Supported
<!-- end id844 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlBundleUnload_res.md#id1 -->

## Function Description

After the system completes inference on the om/om2 model, call this API to unload the model loaded through [aclmdlBundleLoadFromFile](aclmdlBundleLoadFromFile.md) or [aclmdlBundleLoadFromMem](aclmdlBundleLoadFromMem.md) and release resources.

**This API must be used together with other APIs** to dynamically update variables. For details, see the description of [aclmdlBundleLoadFromFile](aclmdlBundleLoadFromFile.md).

## Prototype

```c
aclError aclmdlBundleUnload(uint32_t bundleId)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| bundleId | Input | bundleId returned after the model is successfully loaded by the [aclmdlBundleLoadFromFile](aclmdlBundleLoadFromFile.md) API or the [aclmdlBundleLoadFromMem](aclmdlBundleLoadFromMem.md) API. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
