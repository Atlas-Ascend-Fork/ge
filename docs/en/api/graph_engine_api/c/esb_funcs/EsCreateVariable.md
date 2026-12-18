# EsCreateVariable

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:29:05.722Z pushedAt=2026-12-16T02:04:46.477Z nl=2 -->

## Applicable Products

Full chip support.

## Header File/Library File

- Header file: \#include <ge/esb\_funcs.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Creates a variable node.

## Prototype

```c
EsCTensorHolder *EsCreateVariable(EsCGraphBuilder *graph, int32_t index, const char *name)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graph | Input | Graph builder pointer. |
| index | Input | Node index. |
| name | Input | Node name. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsCTensorHolder * | Returns the created Tensor holder pointer on success, or nullptr on failure. |

## Constraints

This API is supported only for compute graphs: when the graph builder is created as an execute graph (the `kind` in [EsCreateGraphBuilderWithKind](EsCreateGraphBuilderWithKind.md) is `C_GRAPH_EXECUTE`), calling this API returns **nullptr** and reports error code **E10062**.

## Examples

```c
EsCGraphBuilder *graph = EsCreateGraphBuilder("test_graph");
auto variable = EsCreateVariable(graph, 0, "var0");
```
