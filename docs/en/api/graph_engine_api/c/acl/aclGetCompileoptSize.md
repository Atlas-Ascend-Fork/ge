# aclGetCompileoptSize

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:00:21.928Z pushedAt=2026-12-16T02:04:46.361Z nl=2 -->

## Applicable Products

<!-- npu="950" id804 -->
- Ascend 950PR&950DT products: Not supported
<!-- end id804 -->
<!-- npu="A3" id805 -->
- Atlas A3 products: Supported
<!-- end id805 -->
<!-- npu="910b" id806 -->
- Atlas A2 products: Supported
<!-- end id806 -->
<!-- npu="310b" id807 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id807 -->
<!-- npu="310p" id808 -->
- Atlas inference products: Supported
<!-- end id808 -->
<!-- npu="910" id809 -->
- Atlas training products: Supported
<!-- end id809 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclGetCompileoptSize_res.md#id1 -->

## Function Description

You can call this API to obtain the memory size for storing the compilation option value.

Before calling [aclGetCompileopt](aclGetCompileopt.md), you need to allocate memory to store the compilation option value. The memory size can be obtained by calling this API.

## Prototype

```c
size_t aclGetCompileoptSize(aclCompileOpt opt)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| opt | Input | Compile option. See [aclCompileOpt](aclCompileOpt.md) for the type definition. |

## Return Value

Returns the memory size required to store the value of the compilation option, in bytes.
