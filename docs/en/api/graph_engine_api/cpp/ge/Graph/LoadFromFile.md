# LoadFromFile

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:08:40.535Z pushedAt=2026-12-16T02:04:46.546Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Reads a **Graph** from a file.

## Prototype

> [!NOTE]
> The APIs whose data type is **string** will be deprecated in later versions. It is recommended to use the APIs whose data type is not **string**.

```c++
graphStatus LoadFromFile(const std::string &file_name)
graphStatus LoadFromFile(const char_t *file_name)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| file_name | Input | File path and file name. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS(0)**: Success.<br>Other values: Failure. |

## Constraints

- Only files in the air format can be read.
- Only compute graphs support this API: when a graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**.
