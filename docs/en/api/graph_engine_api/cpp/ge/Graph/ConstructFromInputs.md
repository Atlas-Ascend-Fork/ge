# ConstructFromInputs

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:06:46.951Z pushedAt=2026-12-16T02:04:46.542Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Supports generating a **Graph** object based on a user-constructed **Operator** object.

The functionality is the same as that of [SetInputs](SetInputs.md). **SetInputs** will be gradually deprecated, and this API should be used instead.

## Prototype

```c++
static GraphPtr ConstructFromInputs(const std::vector<Operator> &inputs, const AscendString &name)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| inputs | Input | Operator for the input of the entire graph. |
| name | Input | Name of the Graph. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | GraphPtr | Graph pointer, which returns the newly constructed graph. |

## Constraints

Only a graph object of the compute graph category is generated. To construct an execution graph, use `Graph(name, C_GRAPH_EXECUTE)` to construct it and then import it through [SetInputs](SetInputs.md).

## Examples

```c++
GraphPtr graph;
graph =  Graph::ConstructFromInputs(inputs, graph_name);
graph->SetOutputs(outputs);
```
