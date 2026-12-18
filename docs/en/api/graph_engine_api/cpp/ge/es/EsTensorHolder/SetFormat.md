# SetFormat

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:01:24.404Z pushedAt=2026-12-16T02:04:46.529Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the data format of **TensorHolder**.

## Prototype

```c++
EsTensorHolder &SetFormat(const ge::Format format)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| format | Input | Tensor format. For details, see [Format](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md). |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsTensorHolder & | Returns a reference to the current object, supporting chained calls. |

## Constraints

This API is supported only for computation graphs. When the graph builder is created as an execution graph (the `kind` parameter is `C_GRAPH_EXECUTE` when constructed via [EsGraphBuilder](../EsGraphBuilder/EsGraphBuilder_constructor.md)), the setting does not take effect and error code **E10062** is reported.

## Examples

```c++
// 1. Create the graph builder (EsGraphBuilder).
EsGraphBuilder builder("graph_name");
// 2. Add the input node.
EsTensorHolder data0 = builder.CreateInput(0).SetFormat(FORMAT_NCHW); // Set the format type of the output tensor of the input node.
```
