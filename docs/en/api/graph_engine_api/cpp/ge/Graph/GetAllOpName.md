# GetAllOpName

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:08:03.484Z pushedAt=2026-12-16T02:04:46.545Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Obtains the name list of all cached operators registered in the **Graph**.

## Prototype

>[!NOTE]
>The API with the string data type will be deprecated in later versions. You are advised to use the API with a non-string data type.

```c++
graphStatus GetAllOpName(std::vector<std::string> &op_name) const
graphStatus GetAllOpName(std::vector<AscendString> &names) const

```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| op_name | Output | Names of all operators in the **Graph**. |
| names | Output | Names of all operators in the **Graph**. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **SUCCESS**: The operation is successful.<br>**FAILED**: The operation fails. |

## Constraints

- This API is optional and is used together with [AddOp](AddOp.md).
- This API is supported only for compute graphs: when a graph is constructed as an execute graph type (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**.
