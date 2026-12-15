# FindNodeByName

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Description

Finds the GNode in the Graph by node name.

## Prototype

```c++
GNodePtr FindNodeByName(const AscendString &node_name) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| node_name | Input | Name of the node to find. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | GNodePtr | Returns the node pointer when the target node is found; returns `nullptr` when the Graph is invalid or the target node is not found. |

## Constraints

Ensure that the internal graph of Graph has been initialized before calling this API.
