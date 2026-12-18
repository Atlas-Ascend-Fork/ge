# aclmdlQuerySize

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:15:28.109Z pushedAt=2026-12-16T02:04:46.422Z nl=2 -->

## Applicable Products

<!-- npu="950" id337 -->
- Ascend 950PR&950DT products: Supported
<!-- end id337 -->
<!-- npu="A3" id338 -->
- Atlas A3 products: Supported
<!-- end id338 -->
<!-- npu="910b" id339 -->
- Atlas A2 products: Supported
<!-- end id339 -->
<!-- npu="310b" id340 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id340 -->
<!-- npu="310p" id341 -->
- Atlas inference products: Supported
<!-- end id341 -->
<!-- npu="910" id342 -->
- Atlas training products: Supported
<!-- end id342 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlQuerySize_res.md#id1 -->

## Function Description

Obtains the weight memory size and working memory size required for model execution based on the OM or OM2 model file.

When memory is managed by the user, to avoid memory waste, call this API to query the working memory size and weight memory size required for model running before allocating working memory and weight memory. If the shape of the model input data is uncertain, this API cannot be called to query the memory size. In this case, the memory cannot be managed by the user when loading the model, so you need to select a model loading API that uses system-managed memory (for example, [aclmdlLoadFromFile](aclmdlLoadFromFile.md) and [aclmdlLoadFromMem](aclmdlLoadFromMem.md)).

## Prototype

```c
aclError aclmdlQuerySize(const char *fileName, size_t *workSize, size_t *weightSize)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| fileName | Input | Pointer to the model file path, which includes the file name. The user running the program (APP) must have access permission to this path.<br>The model file here is an OM or OM2 model file.<br>For details about how to obtain an OM or OM2 file, see "[--mode](../../../../user_guides/atc_tools/CLI_options/--mode.md)" in *[ATC offline model conversion tool](../../../../user_guides/atc_tools/README.md)*. |
| workSize | Output | Pointer to the working memory size required for model execution, in bytes.<br>This memory is Device memory and must be allocated and released by the user. |
| weightSize | Output | Pointer to the weight memory size required for model execution, in bytes.<br>This memory is Device memory and must be allocated and released by the user. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
