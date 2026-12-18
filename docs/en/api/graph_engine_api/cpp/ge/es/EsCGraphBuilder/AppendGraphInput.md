# AppendGraphInput

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:55:30.840Z pushedAt=2026-12-16T02:04:46.517Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_c\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Adds a graph input at the end of the graph.

## Prototype

```c++
EsCTensorHolder *AppendGraphInput(const ge::char_t *name = nullptr, const ge::char_t *type = nullptr)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Input name, optional. |
| type | Input | Input type, optional. If empty, **Data** is used by default. Values: **Data**, **RefData**, **AippData**, and **AnyData** are supported in the computation graph category; **Data**, **AippData**, and **ConstData** are supported in the execution graph category. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsCTensorHolder * | Tensor holder pointer. |

## Constraints

When the builder is created with the execution graph category (the `kind` parameter is `C_GRAPH_EXECUTE` in the [EsCGraphBuilder](EsCGraphBuilder_constructor_and_destructor.md) constructor), the input type `type` supports only **Data**, **AippData**, and **ConstData**.
