# EsCGraphBuilder Constructor and Destructor

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:56:02.246Z pushedAt=2026-12-16T02:04:46.518Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_c\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

**EsCGraphBuilder** constructor and destructor.

## Prototype

```c++
EsCGraphBuilder()
explicit EsCGraphBuilder(const char *name)
EsCGraphBuilder(const char *name, ge::GraphKind kind)
~EsCGraphBuilder()
EsCGraphBuilder(EsCGraphBuilder &&) noexcept
EsCGraphBuilder &operator=(EsCGraphBuilder &&) noexcept
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Graph name. Constructs the graph builder with the specified name. |
| kind | Input | Graph backend category, whose value is the [C\_GraphKind](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/c_api/C_GraphKind.md) enumeration (`ge::GraphKind` is its alias): `C_GRAPH_COMPUTE` (computation graph, value 0), `C_GRAPH_EXECUTE` (execution graph, value 1). |

## Return Value

None

## Constraints

- In the two-parameter construction API, the graph category is fixed after the builder is created and cannot be changed during the builder's lifetime. Ensure that `name` is a valid name and `kind` is a valid value (`C_GRAPH_COMPUTE` or `C_GRAPH_EXECUTE`).
- The construction APIs that do not specify a graph category (`EsCGraphBuilder()` and `EsCGraphBuilder(name)`) create a computation graph builder by default.
- For a builder created with the execution graph category, some APIs are not supported (for example, TensorDesc write APIs such as **EsCreateVariable** and **EsSetShape**). For details, see the constraint description of the corresponding API.
