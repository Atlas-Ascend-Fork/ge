# Graph Constructor and Destructor

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:08:44.090Z pushedAt=2026-12-16T02:04:46.547Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Graph constructor and destructor.

## Prototype

> [!NOTE]
> The APIs whose data type is string will be deprecated in later versions. It is recommended to use the APIs whose data type is not string and that pass the name parameter. The default parameterless constructor constructs an invalid Graph object.

```c++
explicit Graph(const std::string& name)
explicit Graph(const char *name)
Graph(const char *name, GraphKind kind)
Graph()
~Graph()
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Graph name. Constructs a Graph with the specified name. |
| kind | Input | Graph backend category, with the value being the [C\_GraphKind](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/c_api/C_GraphKind.md) enumeration (`ge::GraphKind` is its alias): `C_GRAPH_COMPUTE` (computation graph, value 0), `C_GRAPH_EXECUTE` (execution graph, value 1). |

## Return Value

The Graph constructor returns an object of the Graph type.

## Constraints

- The graph category is fixed during construction and cannot be changed within the lifecycle of the graph object.
- In the two-parameter constructor, if `name` is a null pointer or `kind` is an illegal value (not `C_GRAPH_COMPUTE` or `C_GRAPH_EXECUTE`), the constructed graph object is illegal, that is, [IsValid](IsValid.md) returns **false**.
- The name-based constructor (`Graph(name)`) creates a computation graph by default.
- For a graph object constructed with the execution graph category, some APIs are not supported (such as [SetTargets](SetTargets.md), [AddOp](AddOp.md), serialization save/load). For details, see the constraint description of the corresponding API.
