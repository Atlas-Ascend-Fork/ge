# SetNeedIteration

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:10:12.116Z pushedAt=2026-12-16T02:04:46.551Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Marks whether the **Graph** needs to be executed iteratively.

## Prototype

```c++
void SetNeedIteration(bool need_iteration)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| need_iteration | Input | Whether the graph needs to be executed iteratively. Values:<br><br>  - **true**: Execute iteratively.<br>  - **false**: Do not execute iteratively. |

## Return Value

None

## Constraints

- Must be used together with **npu\_runconfig/iterations\_per\_loop**, **npu\_runconfig/loop\_cond**, **npu\_runconfig/one**, **npu\_runconfig/zero**, and so on. You need to first construct variable operator nodes named **npu\_runconfig/iterations\_per\_loop**, **npu\_runconfig/loop\_cond**, **npu\_runconfig/one**, and **npu\_runconfig/zero**.
- This API is supported only for computation graphs: when the graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API has no effect and error code **E18888** is reported.
