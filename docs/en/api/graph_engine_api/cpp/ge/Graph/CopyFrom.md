# CopyFrom

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:06:59.371Z pushedAt=2026-12-16T02:04:46.543Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Copies the source graph to generate the target graph.

The **graph\_name** of the target graph preferentially uses the one specified by the user; if not specified, the **graph\_name** of the source graph is used. The **graph\_id/session** ownership must be added by the user after copying.

## Prototype

```c++
graphStatus Graph::CopyFrom(const Graph &src_graph)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| src_graph | Input | Source graph to be copied. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS(0)**: Success.<br>Other values: Failure. |

## Constraints

- The source graph and the target graph (the current graph object) must be of the same graph category. Cross-category copy is not supported: a computation graph category only supports copy from a computation graph as the source graph, and an execution graph category only supports copy from the execution graph as the source graph. Otherwise, the API returns a failure.
- When copying from the execution graph as the source graph, only the root graph is supported (an execution graph that has been mounted as a subgraph under another graph cannot be copied).
- If the copy fails, the content of the target graph (`*this`) remains unchanged.
