# GetParentNode

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Description

Obtains the parent node corresponding to the current subgraph in the parent graph.

## Prototype

```c++
GNodePtr GetParentNode() const
```

## Parameters

None

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | GNodePtr | Returns the parent node pointer when the current Graph is a subgraph and a parent node exists; returns `nullptr` when the Graph is invalid or has no parent node. |

## Constraints

Ensure that the internal graph of Graph has been initialized before calling this API.
