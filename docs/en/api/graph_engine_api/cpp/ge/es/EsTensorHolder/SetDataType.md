# SetDataType

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:00:55.004Z pushedAt=2026-12-16T02:04:46.529Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_tensor\_holder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the data type of the **TensorHolder**.

## Prototype

```c++
EsTensorHolder &SetDataType(const ge::DataType data_type)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| data_type | Input | Data type. For details about data types, see [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md). |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsTensorHolder & | Returns a reference to the current object, supporting chained calls. |

## Constraints

This API is supported only for computation graphs: when the graph builder is created with the execution graph category (the `kind` parameter is `C_GRAPH_EXECUTE` in the [EsGraphBuilder](../EsGraphBuilder/EsGraphBuilder_constructor.md) constructor), the setting does not take effect and error code **E10062** is reported.

## Examples

```c++
// 1. Create a graph builder (EsGraphBuilder).
EsGraphBuilder builder("graph_name");
// 2. Add an input node.
EsTensorHolder data0 = builder.CreateInput(0).SetDataType(DT_INT32); // Set the data type of the output tensor of the input node.
```
