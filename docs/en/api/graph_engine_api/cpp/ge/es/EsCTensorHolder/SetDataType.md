# SetDataType

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:56:34.524Z pushedAt=2026-12-16T02:04:46.519Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_c\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the data type.

## Prototype

```c++
ge::Status SetDataType(const ge::DataType data_type)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| data_type | Input | Data type. For details, see [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/ge_namespace/DataType.md). |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | ge::Status | Operation status.<br><br>  - **0**: Success<br>  - **1**: Failure |

## Constraints

This API is supported only for computation graphs: if the graph builder to which the tensor belongs is created as an execution graph (the `kind` parameter is `C_GRAPH_EXECUTE` when the [EsCGraphBuilder](../EsCGraphBuilder/EsCGraphBuilder_constructor_and_destructor.md) constructor is called), calling this API fails and error code **E10062** is reported.
