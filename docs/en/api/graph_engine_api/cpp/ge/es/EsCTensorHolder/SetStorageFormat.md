# SetStorageFormat

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:58:22.235Z pushedAt=2026-12-16T02:04:46.523Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_c\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the storage data format.

## Prototype

```c++
ge::Status SetStorageFormat(const ge::Format format)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| format | Input | Storage data format. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | ge::Status | Operation status.<br><br>  - **0**: Success<br>  - **1**: Failure |

## Constraints

This API is supported only for compute graphs. If the graph builder to which the tensor belongs is created as an execution graph category (the `kind` parameter is `C_GRAPH_EXECUTE` when constructing [EsCGraphBuilder](../EsCGraphBuilder/EsCGraphBuilder_constructor_and_destructor.md)), calling this API fails and error code **E10062** is reported.
