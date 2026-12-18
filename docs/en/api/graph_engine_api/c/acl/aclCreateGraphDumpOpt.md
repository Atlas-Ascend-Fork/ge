# aclCreateGraphDumpOpt

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T05:58:29.248Z pushedAt=2026-12-16T02:04:46.355Z nl=2 -->

## Applicable Products

<!-- npu="950" id323 -->
- Ascend 950PR&950DT products: Supported
<!-- end id323 -->
<!-- npu="A3" id324 -->
- Atlas A3 products: Supported
<!-- end id324 -->
<!-- npu="910b" id325 -->
- Atlas A2 products: Supported
<!-- end id325 -->
<!-- npu="310b" id326 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id326 -->
<!-- npu="310p" id327 -->
- Atlas inference products: Supported
<!-- end id327 -->
<!-- npu="910" id328 -->
- Atlas training products: Supported
<!-- end id328 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclCreateGraphDumpOpt_res.md#id1 -->

## Function Description

Creates data of the aclGraphDumpOption type, which represents the Dump configuration information of a single-operator graph and is used to set options for graph Dump. Currently no options are available; this data type is reserved for future extension.

## Prototype

```c
aclGraphDumpOption *aclCreateGraphDumpOpt()
```

## Parameters

None

## Return Value

- Returns a pointer of the aclGraphDumpOption type on success.
- Returns nullptr, indicating failure.
