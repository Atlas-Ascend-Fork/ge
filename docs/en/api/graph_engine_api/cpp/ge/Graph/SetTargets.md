# SetTargets

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:10:14.689Z pushedAt=2026-12-16T02:04:46.554Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Sets the list of end nodes of the **Graph**.

The operators in this list must be executed, but their outputs are not returned to the user.

## Prototype

```c++
Graph &SetTargets(const std::vector<Operator> &targets)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| targets | Input | List of end nodes. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | [Graph](Graph.md)& | Returns the caller itself. |

## Constraints

- This API must be called as the last step of graph construction. Deleting **Outputs** or **Targets** nodes after calling this API may cause exceptions.
- Only computation graphs support this API. When the graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API has no effect. The return value is still a reference to the current graph object, so the failure cannot be detected through the return value. Error code **E18888** is reported.
