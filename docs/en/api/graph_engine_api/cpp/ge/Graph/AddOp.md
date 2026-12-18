# AddOp

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:06:12.537Z pushedAt=2026-12-16T02:04:46.541Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

User operator cache API. Through this API, operators without connection relationships can be cached in the graph for query and object retrieval.

## Prototype

```c++
graphStatus AddOp(const ge::Operator &op)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| op | Input | Operator to be added. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **SUCCESS**: Operation succeeded.<br>**FAILED**: Operation failed. |

## Constraints

- This API is optional and is mainly used to share operator objects across functions. When you switch between functions to construct graphs, an operator object may be inaccessible to other functions because it is a local variable of a specific function. In this case, you can register the operator with the graph, and other functions can then get the previously created operator object via the graph. Once registered, the operator is held by the graph and exists until the graph is destroyed.
- Only compute graphs support this API. When the graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**.
