# SetOriginShape

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:57:17.305Z pushedAt=2026-12-16T02:04:46.521Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_c\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the shape of the original data.

## Prototype

```c++
ge::Status SetOriginShape(const ge::Shape &shape)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| shape | Input | Shape of the original data. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | ge::Status | Operation status.<br><br>  - **0**: Success<br>  - **1**: Failure |

## Constraints

This API is supported only for compute graphs: when the graph builder to which the tensor belongs is created as an execution graph category (the `kind` is `C_GRAPH_EXECUTE` when [EsCGraphBuilder](../EsCGraphBuilder/EsCGraphBuilder_constructor_and_destructor.md) is constructed), calling this API fails and error code **E10062** is reported.
