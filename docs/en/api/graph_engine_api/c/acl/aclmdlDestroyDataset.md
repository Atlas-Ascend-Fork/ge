# aclmdlDestroyDataset

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:07:05.096Z pushedAt=2026-12-16T02:04:46.387Z nl=2 -->

## Applicable Products

<!-- npu="950" id197 -->
- Ascend 950PR&950DT products: Supported
<!-- end id197 -->
<!-- npu="A3" id198 -->
- Atlas A3 products: Supported
<!-- end id198 -->
<!-- npu="910b" id199 -->
- Atlas A2 products: Supported
<!-- end id199 -->
<!-- npu="310b" id200 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id200 -->
<!-- npu="310p" id201 -->
- Atlas inference products: Supported
<!-- end id201 -->
<!-- npu="910" id202 -->
- Atlas training products: Supported
<!-- end id202 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlDestroyDataset_res.md#id1 -->

## Function Description

Destroys the aclmdlDataset data created by the [aclmdlCreateDataset](aclmdlCreateDataset.md) API.

## Prototype

```c
aclError aclmdlDestroyDataset(const aclmdlDataset *dataset)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dataset | Input | Pointer to the aclmdlDataset object to be destroyed. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
