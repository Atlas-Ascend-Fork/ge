# SetShape

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:01:42.985Z pushedAt=2026-12-16T02:04:46.531Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the shape of the **TensorHolder**.

## Prototype

```c++
EsTensorHolder &SetShape(const std::vector<int64_t> &dims)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dims | Input | Tensor dimension vector. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsTensorHolder & | Returns a reference to the current object, supporting chained calls. |

## Constraints

This API is supported only for computation graphs. When the graph builder is created as an execution graph (the `kind` parameter is `C_GRAPH_EXECUTE` when [EsGraphBuilder](../EsGraphBuilder/EsGraphBuilder_constructor.md) is constructed), the setting does not take effect and error code **E10062** is reported.

## Examples

```c++
// 1. Create a graph builder (EsGraphBuilder).
EsGraphBuilder builder("graph_name");
// 2. Add an input node.
EsTensorHolder data0 = builder.CreateInput(0).SetShape({1, 3, 224, 224}); // Set the shape of the output tensor of the input node.
```
