# EsSetOriginSymbolShape

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:30:06.309Z pushedAt=2026-12-16T02:04:46.479Z nl=2 -->

## Applicable Products

Full chip support.

## Header File/Library File

- Header file: \#include <ge/esb\_funcs.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the symbolic representation of the Tensor shape. If not set, no symbolic information is used by default.

## Prototype

```c
uint32_t EsSetOriginSymbolShape(EsCTensorHolder *tensor, const char *const *shape, int64_t dim_num);
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| tensor | Input | Tensor holder pointer. |
| shape | Input | Pointer to the array of symbolic shape strings. |
| dim_num | Input | Number of symbolic shape strings. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | uint32_t | Returns 0 on success; otherwise, returns a non-zero value. |

## Constraints

This API is supported only for compute graphs: if the graph builder to which the tensor belongs is created as an execution graph category (`kind` in [EsCreateGraphBuilderWithKind](EsCreateGraphBuilderWithKind.md) is `C_GRAPH_EXECUTE`), calling this API fails and returns a non-zero value, and error code **E10062** is reported.

## Examples

```c
/ 1. Create a graph builder (EsCGraphBuilder)
EsCGraphBuilder *builder = EsCreateGraphBuilder("graph_name");
// 2. Add the start node
EsCTensorHolder *data0 = EsCreateInput(builder, 0); // Add the 0th input node, which defaults to a [] scalar
const char* input_shape[] = {"a", "b", "c", "d"};
// Calculate the number of dimensions (dim_num)
int64_t dim_num = sizeof(input_shape) / sizeof(input_shape[0]); // The result is 4
EsSetOriginSymbolShape(data0, input_shape, dim_num); //Set the symbolic expression for the shape of the 0th input node
```
