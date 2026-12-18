# aclmdlSetExternalWeightAddress

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:18:54.520Z pushedAt=2026-12-16T02:04:46.438Z nl=2 -->

## Applicable Products

<!-- npu="950" id57 -->
- Ascend 950PR&950DT products: Supported
<!-- end id57 -->
<!-- npu="A3" id58 -->
- Atlas A3 products: Supported
<!-- end id58 -->
<!-- npu="910b" id59 -->
- Atlas A2 products: Supported
<!-- end id59 -->
<!-- npu="310b" id60 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id60 -->
<!-- npu="310p" id61 -->
- Atlas inference products: Supported
<!-- end id61 -->
<!-- npu="910" id62 -->
- Atlas training products: Supported
<!-- end id62 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclmdlSetExternalWeightAddress_res.md#id1 -->

## Function Description

Configures the Device memory for storing external weights. The caller must copy the external weight data to this memory before om or om2 model loading. If there are multiple external weight files, call this API multiple times.

During model loading, each **FileConstant** node in the computation graph saves the path of the corresponding external weight file (for example, /xx/../weight\_hasid1). The Graph Engine (GE) checks, based on the file name in the path (for example, **weight\_hasid1**), whether the user has configured device memory for external weights. If configured, the device memory address is used directly; otherwise, GE applies for a block of device memory by itself, reads the external weight file, and copies the external weight data to the device memory. The memory is released when the model is unloaded.

![](figures/external_weight_files.png)

**This API must be used together with the following APIs** to implement model loading:

1. Call the [aclmdlCreateConfigHandle](aclmdlCreateConfigHandle.md) API to create a configuration object for model loading.
2. (Optional) Call the [aclmdlSetExternalWeightAddress](aclmdlSetExternalWeightAddress.md) API to configure the Device memory for storing external weights.
3. Call the [aclmdlSetConfigOpt](aclmdlSetConfigOpt.md) API multiple times to set the value of each attribute in the configuration object.
4. Call the [aclmdlLoadWithConfig](aclmdlLoadWithConfig.md) API to specify the configuration information required for model loading and load the model.
5. After the model is loaded successfully, call the [aclmdlDestroyConfigHandle](aclmdlDestroyConfigHandle.md) API to destroy the configuration object.

## Prototype

```c
aclError aclmdlSetExternalWeightAddress(aclmdlConfigHandle *handle, const char *weightFileName, void *devPtr, size_t size)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| handle | Output | Pointer to the configuration object for model loading. For the type definition, see [aclmdlConfigHandle](aclmdlConfigHandle.md).<br>Call [aclmdlCreateConfigHandle](aclmdlCreateConfigHandle.md) in advance to create this object. |
| weightFileName | Input | Name of the external weight file, excluding the path.<br>Generally, when the om or om2 model file size is limited or the model file is encrypted, the weight file needs to be loaded separately. Therefore, when building the model, save the weights in a separate file. For example, when using the ATC tool to generate an om or om2 file, set the --external_weight parameter to 1 (1 means saving the weights of the Const/Constant nodes in the original network to a separate file). |
| devPtr | Input | Pointer to the memory address on the Device where the external weights are stored.<br>This Device memory is managed by you and cannot be released during model execution. |
| size | Input | Memory size, in bytes, which must be 32-byte aligned. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
