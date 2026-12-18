# EsSetDataType

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:29:16.893Z pushedAt=2026-12-16T02:04:46.477Z nl=2 -->

## Applicable Products

Full chip support.

## Header File/Library File

- Header file: \#include <ge/esb\_funcs.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the data type of the Tensor. If not set, the default is float.

## Prototype

```c
uint32_t EsSetDataType(EsCTensorHolder *tensor, C_DataType data_type)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| tensor | Input | Tensor holder pointer. |
| data_type | Input | Data type. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | uint32_t | 0 on success; otherwise, a failure value. |

## Constraints

This API is supported only for computation graphs: when the graph builder to which the tensor belongs is created as an execution graph (`kind` is `C_GRAPH_EXECUTE` in [EsCreateGraphBuilderWithKind](EsCreateGraphBuilderWithKind.md)), calling this API returns a non-zero value on failure and reports error code **E10062**.

## Examples

```c
/ 1. Create the graph builder (EsCGraphBuilder).
EsCGraphBuilder *builder = EsCreateGraphBuilder("graph_name");
// 2. Add the start node.
EsCTensorHolder *data0 = EsCreateInput(builder, 0); // Add the 0th input node, defaulting to the FLOAT type.
EsSetDataType(data0, C_DT_INT32); // Set the data type of the 0th input node.
```
