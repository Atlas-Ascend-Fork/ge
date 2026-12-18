# AddSubGraph

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:06:12.295Z pushedAt=2026-12-16T02:04:46.540Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Adds a subgraph.

The **name** of the subgraph is used as the key, and duplicates are not allowed. If a subgraph with the same **name** is added, the subgraph addition fails.

## Prototype

```c++
graphStatus AddSubGraph(const Graph &subgraph)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| subgraph | Input | Subgraph instance to be added. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS**: The subgraph is added successfully.<br>Others: The subgraph addition fails. |

## Constraints

The subgraph must have the same graph category as the current graph object: a compute graph supports only compute graph subgraphs, and an execute graph supports only execute graph subgraphs. Adding a subgraph across categories (for example, mounting an execute graph under a compute graph) returns **PARAM_INVALID**.
