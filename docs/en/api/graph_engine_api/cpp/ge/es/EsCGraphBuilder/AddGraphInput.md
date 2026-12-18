# AddGraphInput

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:55:27.195Z pushedAt=2026-12-16T02:04:46.516Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_c\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Adds a graph input at the specified position.

## Prototype

```c++
EsCTensorHolder *AddGraphInput(int32_t index, const ge::char_t *name = nullptr, const ge::char_t *type = nullptr, C_DataType data_type = C_DT_FLOAT, C_Format format = C_FORMAT_ND, const int64_t *dims = nullptr, int64_t dim_num = 0)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| index | Input | Input index position. |
| name | Input | Input name, optional. |
| type | Input | Input type. Optional. Defaults to **Data** if empty. Values: **Data**, **RefData**, **AippData**, and **AnyData** are supported under the computation graph category; **Data**, **AippData**, and **ConstData** are supported under the execution graph category. |
| data_type | Input | Data type, defaulting to C_DT_FLOAT. |
| format | Input | Data format, defaulting to C_FORMAT_ND. |
| dims | Input | Dimension array, optional. |
| dim_num | Input | Number of dimensions, defaulting to 0. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsCTensorHolder * | Tensor holder pointer. |

## Constraints

When the builder is created with the execution graph category (the `kind` parameter is `C_GRAPH_EXECUTE` when constructing [EsCGraphBuilder](EsCGraphBuilder_constructor_and_destructor.md)), the input type `type` supports only **Data**, **AippData**, and **ConstData**.
