# Dump

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:07:04.755Z pushedAt=2026-12-16T02:04:46.542Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Serializes the **graph** into an **ostream**.

It does not include data such as weights; it only includes the graph structure and related attributes.

## Prototype

```c++
graphStatus Dump(DumpFormat format, std::ostream &o_stream) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| format | Input | Format of the dump file, such as onnx and txt. For the DumpFormat enum, see [DumpFormat](../DumpFormat.md). |
| o_stream | Input | Output stream. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **GRAPH_SUCCESS(0)**: Success.<br>Other values: Failure. |

## Constraints

Both computation graphs and execution graphs support this API. When a graph object constructed with the execution graph category calls this API, the execution graph is internally converted into an equivalent read-only snapshot of the computation graph before output. The snapshot is not written back and does not affect the original graph structure.
