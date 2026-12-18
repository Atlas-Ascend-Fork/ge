# DumpToFile

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:07:24.850Z pushedAt=2026-12-16T02:04:46.544Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Serializes the **graph** to a file in the execution path.

It does not contain data such as weights, but only the graph structure and related attributes.

## Prototype

```c++
graphStatus DumpToFile(DumpFormat format, const AscendString &suffix) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| format | Input | Format of the dump file, such as onnx and txt. For the DumpFormat enumeration, see [DumpFormat](../DumpFormat.md). |
| suffix | Input | Prefix of the file name. For example, in **ge_proto_xxxx_GraphPreRunBegin.txt**, **GraphPreRunBegin** is the prefix. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS(0)**: Success.<br>Other values: Failure. |

## Constraints

This API is supported for both computation graphs and execution graphs. When a graph object constructed with the execution graph category calls this API, the execution graph is internally converted into an equivalent read-only snapshot of the computation graph before output. The snapshot is not written back and does not affect the original graph structure.
