# SetOriginSymbolShape

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:01:31.324Z pushedAt=2026-12-16T02:04:46.530Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the original symbolic shape of the **TensorHolder**.

## Prototype

```c++
EsTensorHolder &SetOriginSymbolShape(const std::vector<const char *> &dims)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dims | Input | Vector of symbolic dimension names. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsTensorHolder & | Returns a reference to the current object, supporting chained calls. |

## Constraints

This API is supported only for compute graphs: when the graph builder is created as an execution graph (the `kind` parameter is `C_GRAPH_EXECUTE` when the [EsGraphBuilder](../EsGraphBuilder/EsGraphBuilder_constructor.md) constructor is called), the setting does not take effect and error code **E10062** is reported.

## Examples

```c++
// 1. Create a graph builder (EsGraphBuilder).
EsGraphBuilder builder("graph_name");
// 2. Add an input node.
EsTensorHolder data0 = builder.CreateInput(0).SetOriginSymbolShape({"a", "b", "c", "d"}); // Set the symbolic shape of the output tensor of the input node.
```
