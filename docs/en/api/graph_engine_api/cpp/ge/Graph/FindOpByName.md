# FindOpByName

<!-- md-trans-meta sourceCommit=0c4c5fdd397185e5fd47c7ae38760e50b8dc8859 translatedAt=2026-12-07T07:07:36.401Z pushedAt=2026-12-16T02:04:46.544Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Function Description

Obtains the **op** object cached in the **Graph** based on the operator name.

## Prototype

> [!NOTE]
> The API with the string data type will be deprecated in later versions. It is recommended to use the API with a non-string data type.

```c++
graphStatus FindOpByName(const std::string &name, ge::Operator &op) const
graphStatus FindOpByName(const char_t *name, ge::Operator &op) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Name of the operator to be obtained. |
| op | Output | **op** object required by the user. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | **SUCCESS**: The operator instance is obtained successfully.<br>**FAILED**: No **op** object is registered in the Graph under this name. |

## Constraints

- This API is optional and is used together with [AddOp](AddOp.md).
- This API is supported only for compute graphs: when the graph is constructed as an execution graph (`Graph(name, C_GRAPH_EXECUTE)`), calling this API returns **GRAPH_FAILED** and reports error code **E18888**.
