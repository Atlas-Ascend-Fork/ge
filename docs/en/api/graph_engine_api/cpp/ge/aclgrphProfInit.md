# aclgrphProfInit

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:39:56.295Z pushedAt=2026-12-16T02:04:46.491Z nl=2 -->

## Applicable Products

<!-- npu="950" id1 -->
- Ascend 950PR&950DT products: Supported
<!-- end id1 -->
<!-- npu="A3" id2 -->
- Atlas A3 products: Supported
<!-- end id2 -->
<!-- npu="910b" id3 -->
- Atlas A2 products: Supported
<!-- end id3 -->
<!-- npu="310b" id4 -->
- Atlas 200I/500 A2 inference products: Not supported
<!-- end id4 -->
<!-- npu="310p" id5 -->
- Atlas inference products: Supported
<!-- end id5 -->
<!-- npu="910" id6 -->
- Atlas training products: Supported
<!-- end id6 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/cpp/ge/aclgrphProfInit_res.md#id1 -->

## Header File/Library File

- Header file: \#include <ge/ge\_prof.h\>
- Library file: libmsprofiler.so

## Function Description

Initializes profiling and sets profiling parameters (currently used to set the path for saving profile data files).

## Prototype

```c++
Status aclgrphProfInit(const char *profiler_path, uint32_t length)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| profiler_path | Input | Path for saving profile data files. Both absolute and relative paths are supported. |
| length | Input | Length of profiler_path, in bytes. The maximum length is 4096 bytes. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | Status | **SUCCESS**: Success.<br>**FAILED**: Failure.<br>**ACL_ERROR_FEATURE_UNSUPPORTED**: Calling **aclgrphProfInit** is not supported in dynamic profiling scenarios. |

## Constraints

- Calling **aclgrphProfInit** multiple times is not supported. This API must be used in pairs with [aclgrphProfFinalize](aclgrphProfFinalize.md): call **aclgrphProfInit** first and then **aclgrphProfFinalize**.
- It is recommended to call this API after [GEInitialize](./Session/GEInitialize.md) and before [AddGraph](./Session/AddGraph.md), so that profile data can be collected when **AddGraph** is called.
