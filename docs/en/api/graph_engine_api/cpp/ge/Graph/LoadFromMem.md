# LoadFromMem

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:09:07.484Z pushedAt=2026-12-16T02:04:46.548Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Reads the serialized **Graph** from memory.

## Prototype

```c++
graphStatus LoadFromMem(const GraphBuffer &graph_buffer)
graphStatus LoadFromMem(const uint8_t *data, const size_t len)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graph_buffer | Input | Buffer of the **Graph** to be read. |
| data | Input | Starting memory address of the **Graph** to be read. |
| len | Input | Memory length of the **Graph** to be read. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS(0)**: Success.<br>Other values: Failure. |

## Constraints

- Only files in the air format are supported.
- Only computation graphs support this API: when a graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**.
