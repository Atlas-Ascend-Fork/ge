# SetOriginSymbolShape

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:57:41.863Z pushedAt=2026-12-16T02:04:46.522Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_c\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the original symbol shape.

## Prototype

```c++
ge::Status SetOriginSymbolShape(const char *const *shape_str, const int64_t shape_str_num)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| shape_str | Input | Array of shape strings. |
| shape_str_num | Input | Number of shape strings. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | ge::Status | Operation status.<br><br>  - **0**: Success<br>  - **1**: Failure |

## Constraints

This API is supported only for computation graphs: when the graph builder to which the tensor belongs is created as an execution graph ([EsCGraphBuilder](../EsCGraphBuilder/EsCGraphBuilder_constructor_and_destructor.md) with `kind` set to `C_GRAPH_EXECUTE` during construction), calling this API fails and error code **E10062** is reported.
