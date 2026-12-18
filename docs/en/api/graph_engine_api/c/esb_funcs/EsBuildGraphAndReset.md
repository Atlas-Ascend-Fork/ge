# EsBuildGraphAndReset

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T06:28:18.268Z pushedAt=2026-12-16T02:04:46.475Z nl=2 -->

## Applicable Products

Full chip support.

## Header File/Library File

- Header file: \#include <ge/esb\_funcs.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

This API returns a pointer to a ge::Graph instance, and ownership is transferred to the caller.

## Prototype

```c
EsCGraph *EsBuildGraphAndReset(EsCGraphBuilder *graph)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graph | Input | Graph builder pointer. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsCGraph * | Returns the graph pointer on success, or nullptr on failure. Ownership is transferred to the caller, and the graph builder is no longer available after the call. |

## Constraints

When the graph builder is created with the execution graph category (where `kind` is `C_GRAPH_EXECUTE` in [EsCreateGraphBuilderWithKind](EsCreateGraphBuilderWithKind.md)), this API builds and returns a **ge::Graph** object of the execution graph category, which is consistent with the builder category. Computation graph normalization is not performed for the execution graph category.

## Examples

```c
EsCGraphBuilder *graph = EsCreateGraphBuilder("test_graph");
auto *tensor = EsCreateGraphInput(graph, 0);
EsCGraph *build_graph = EsBuildGraphAndReset(graph);
```
