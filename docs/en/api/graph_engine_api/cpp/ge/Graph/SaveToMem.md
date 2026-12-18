# SaveToMem

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:10:10.006Z pushedAt=2026-12-16T02:04:46.550Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Saves the serialized Graph to memory.

## Prototype

```c++
graphStatus SaveToMem(GraphBuffer &graph_buffer) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graph_buffer | Output | Buffer of the saved Graph. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS(0)**: success.<br>Other values: failure. |

## Constraints

- The content saved in memory is in air format and can be restored to a graph object through the [LoadFromMem](LoadFromMem.md) API.
- This API is supported only for compute graphs: when a graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**.
