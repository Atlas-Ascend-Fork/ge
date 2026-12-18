# EsSetShape

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:30:17.995Z pushedAt=2026-12-16T02:04:46.479Z nl=2 -->

## Applicable Products

Full chip support.

## Header File/Library File

- Header file: \#include <ge/esb\_funcs.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the shape of the Tensor. If not set, it defaults to \[\], that is, a scalar.

## Prototype

```c
uint32_t EsSetShape(EsCTensorHolder *tensor, const int64_t *shape, int64_t dim_num)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| tensor | Input | Holder pointer. |
| shape | Input | Array pointer. |
| dim_num | Input | Number of dimensions in the array. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | uint32_t | Returns 0 on success; otherwise, returns a non-zero value. |

## Constraints

This API is supported only for compute graphs: when the graph builder to which the tensor belongs is created as an execution graph ([EsCreateGraphBuilderWithKind](EsCreateGraphBuilderWithKind.md) with `kind` set to `C_GRAPH_EXECUTE`), calling this API fails and returns a non-zero value, and error code **E10062** is reported.

## Examples

```c
/ 1. Create the graph builder (EsCGraphBuilder).
EsCGraphBuilder *builder = EsCreateGraphBuilder("graph_name");
// 2. Add the start node.
EsCTensorHolder *data0 = EsCreateInput(builder, 0); // Add the 0th input node, which defaults to [] scalar.
int64_t input_shape[] = {1, 3, 224, 224};
// Calculate the number of dimensions (dim_num).
int64_t dim_num = sizeof(input_shape) / sizeof(input_shape[0]); // The result is 4.
EsSetShape(data0, input_shape, dim_num); // Set the shape of the 0th input node.
```
