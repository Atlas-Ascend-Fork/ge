# EsGraphBuilder Constructor

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:00:31.312Z pushedAt=2026-12-16T02:04:46.528Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Constructor that creates a graph builder with a specified name. It can specify the graph backend type (computation graph or execution graph).

## Prototype

```c++
explicit EsGraphBuilder(const char *name) : graph_builder_(EsCreateGraphBuilder(name), EsDestroyGraphBuilder) {}
EsGraphBuilder(const char *name, GraphKind kind) : graph_builder_(EsCreateGraphBuilderWithKind(name, kind), EsDestroyGraphBuilder) {}
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Name of the graph to be built. If **nullptr**, the default name "graph" is used. |
| kind | Input | Graph backend type, with the value being the [C\_GraphKind](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/c_api/C_GraphKind.md) enumeration (`ge::GraphKind` is its alias): `C_GRAPH_COMPUTE` (computation graph, value 0), `C_GRAPH_EXECUTE` (execution graph, value 1). |

## Return Value

None

## Constraints

- In the two-parameter construction API, the graph type is fixed after the builder is created and cannot be changed during the builder's lifetime. If `kind` is an invalid value, the graph builder pointer inside the builder is null, and subsequent graph construction APIs are unavailable.
- The construction API that does not specify a graph type (`EsGraphBuilder(name)`) creates a computation graph builder by default.
- For a builder created with the execution graph type, some APIs are not supported (for example, TensorDesc write APIs such as [CreateVariable](CreateVariable.md) and [SetShape](../EsTensorHolder/SetShape.md)). For details, see the constraint description of the corresponding API.

## Examples

```c++
// 1. Create a graph builder (EsGraphBuilder), which defaults to a computation graph.
EsGraphBuilder builder("graph_name");

// 2. Create a graph builder of the execution graph type.
EsGraphBuilder execute_builder("graph_name", C_GRAPH_EXECUTE);
```
