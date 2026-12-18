# EsSetFormat

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:29:54.259Z pushedAt=2026-12-16T02:04:46.478Z nl=2 -->

## Applicable Products

Full chip support.

## Header File/Library File

- Header file: \#include <ge/esb\_funcs.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the memory format of the tensor. If not set, the default format is ND.

## Prototype

```c
uint32_t EsSetFormat(EsCTensorHolder *tensor, C_Format format)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| tensor | Input | Tensor holder pointer. |
| format | Input | Format type. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | uint32_t | Returns 0 on success; otherwise, returns a non-zero value. |

## Constraints

This API is supported only for compute graphs: when the graph builder to which the tensor belongs is created as an execution graph category (`kind` is `C_GRAPH_EXECUTE` in [EsCreateGraphBuilderWithKind](EsCreateGraphBuilderWithKind.md)), calling this API returns a non-zero value on failure and reports error code **E10062**.

## Examples

```c
/ 1. Create a graph builder (EsCGraphBuilder).
EsCGraphBuilder *builder = EsCreateGraphBuilder("graph_name");
// 2. Add the start node.
EsCTensorHolder *data0 = EsCreateInput(builder, 0); // Add the 0th input node, defaulting to the ND format.
EsSetFormat(data0, C_FORMAT_NCHW); // Set the data format of the 0th input node to NCHW.
```
