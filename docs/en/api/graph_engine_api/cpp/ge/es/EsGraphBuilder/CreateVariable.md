# CreateVariable

<!-- md-trans-meta sourceCommit=ebcdd9ae3df98b86dccb37ddbe1f3aee9d0039ee translatedAt=2026-12-07T07:00:05.687Z pushedAt=2026-12-16T02:04:46.527Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header/Library Files

- Header file: \#include <ge/es\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Creates a variable node.

## Prototype

```c++
EsTensorHolder CreateVariable(int32_t index, const char *name)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| index | Input | Variable node index. |
| name | Input | Variable node name. Variables with the same name are shared, so it must be explicitly specified. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsTensorHolder | Returns the created variable tensor holder, or an invalid **EsTensorHolder** on failure. |

## Constraints

This API is supported only for compute graphs: when the graph builder is created with the execution graph category (`kind` is `C_GRAPH_EXECUTE` during [EsGraphBuilder](EsGraphBuilder_constructor.md) construction), calling this API fails and returns an invalid **EsTensorHolder**, and error code **E10062** is reported.

## Examples

```c++
EsGraphBuilder builder("test_graph");
auto v1 = builder.CreateVariable(0, "var0");
```
