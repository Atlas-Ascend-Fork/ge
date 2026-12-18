# aclmdlGetDatasetNumBuffers

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:09:02.358Z pushedAt=2026-12-16T02:04:46.396Z nl=2 -->

## Applicable Products

<!-- npu="950" id713 -->
- Ascend 950PR&950DT products: Supported
<!-- end id713 -->
<!-- npu="A3" id714 -->
- Atlas A3 products: Supported
<!-- end id714 -->
<!-- npu="910b" id715 -->
- Atlas A2 products: Supported
<!-- end id715 -->
<!-- npu="310b" id716 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id716 -->
<!-- npu="310p" id717 -->
- Atlas inference products: Supported
<!-- end id717 -->
<!-- npu="910" id718 -->
- Atlas training products: Supported
<!-- end id718 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlGetDatasetNumBuffers_res.md#id1 -->

## Function Description

Obtains the number of aclDataBuffer objects in aclmdlDataset.

## Prototype

```c
size_t aclmdlGetDatasetNumBuffers(const aclmdlDataset *dataset)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dataset | Input | Pointer to the aclmdlDataset type.<br>Call [aclmdlCreateDataset](aclmdlCreateDataset.md) in advance to create data of the aclmdlDataset type. |

## Return Value

Returns the number of aclDataBuffer objects.
