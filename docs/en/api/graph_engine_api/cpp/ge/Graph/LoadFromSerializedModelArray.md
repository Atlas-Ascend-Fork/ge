# LoadFromSerializedModelArray

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:09:09.755Z pushedAt=2026-12-16T02:04:46.549Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Restores a **Graph** from the serialized data of **ModelDef**.

## Prototype

```c++
graphStatus LoadFromSerializedModelArray(const void *serialized_model, size_t size)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| serialized_model | Input | Pointer to the serialized data of **ModelDef**. |
| size | Input | Length of the serialized data of **ModelDef**. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS**(0): Success.<br>Other values: Failure. |

## Constraints

- Only files in the air format are supported for reading.
- This API is supported only for compute graphs. When a graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**.
