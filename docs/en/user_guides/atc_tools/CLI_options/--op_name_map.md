# --op\_name\_map

<!-- md-trans-meta sourceCommit=728dfd924485a36434a66fbaae36ad36ba4e2639 translatedAt=2026-12-07T06:30:39.144Z pushedAt=2026-12-15T10:46:00.877Z nl=2 -->

## Applicable Products

<!-- npu="950" id6 -->
- Ascend 950PR&950DT products: Not supported
<!-- end id6 -->
<!-- npu="A3" id5 -->
- Atlas A3 products: Not supported
<!-- end id5 -->
<!-- npu="910b" id4 -->
- Atlas A2 products: Not supported
<!-- end id4 -->
<!-- npu="310b" id3 -->
- Atlas 200I/500 A2 inference products: Supported
<!-- end id3 -->
<!-- npu="310p" id2 -->
- Atlas inference products: Supported
<!-- end id2 -->
<!-- npu="910" id1 -->
- Atlas training products: Supported
<!-- end id1 -->

<!-- @ref: ge/res/docs/zh/user_guides/atc_tools/CLI_options/--op_name_map_res.md#id1 -->

## Function Description

Specifies the path and file name of the extended operator (non-standard operator) mapping configuration file. An extended operator may have different functions in different networks, and this parameter can specify the mapping from the extended operator to the extended operator that actually runs in a specific network.

In a Caffe network, layers that have the same type name but different computation functions, such as the DetectionOutput layer, must be specified as detection operator types such as **FSRDetectionOutput** and **SSDDetectionOutput** through operator mapping. Otherwise, the generated offline model fails to execute.

This parameter applies only to the Caffe framework.

## Related Parameters

- This parameter can be used only when the value of [--framework](--framework.md) is **0**. When the value of [--framework](--framework.md) is **1** and the network model is a MindSpore framework model, setting this parameter is invalid, but the model conversion succeeds.

## Parameter Values

**Parameter value:**
Path and file name of the extended operator mapping configuration file.

**Parameter value format:**
Path and file name, which can contain uppercase and lowercase letters (a-z, A-Z), digits (0-9), underscores (\_), hyphens (-), periods (.), and Chinese characters.

## Recommended Configuration and Benefits

None

## Example

The following is an example of the content of the extended operator mapping configuration file (the file name is **_opname\_map.cfg_** as an example):

```text
DetectionOutput:SSDDetectionOutput
```

Upload the configured **_opname\_map.cfg_** to any directory on the server where the ATC tool is located, for example, **$HOME/module**. The following is an example:

```bash
atc --op_name_map=$HOME/module/opname_map.cfg ...
```

## Dependencies and Constraints

None
