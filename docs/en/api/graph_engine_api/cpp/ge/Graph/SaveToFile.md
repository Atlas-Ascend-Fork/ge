# SaveToFile

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:09:44.043Z pushedAt=2026-12-16T02:04:46.549Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Saves the serialized Graph structure to a file.

## Prototype

> [!NOTE]
> The API with the string data type will be deprecated in later versions. It is recommended to use the API with a non-string data type.

```c++
graphStatus SaveToFile(const std::string &file_name) const
graphStatus SaveToFile(const char_t *file_name) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| file_name | Input | Path and name of the file to be saved. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS(0)**: Success.<br>Other values: Failure. |

## Constraints

- The saved file is in the air format and can be restored to a graph object through the [LoadFromFile](LoadFromFile.md) API.
- Only compute graphs support this API: when a graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**. Execution graphs do not support serialization-based saving. To view the graph structure, use the [Dump](Dump.md) or [DumpToFile](DumpToFile.md) API.
