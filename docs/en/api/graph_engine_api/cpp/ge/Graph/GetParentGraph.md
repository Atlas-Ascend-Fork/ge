# GetParentGraph

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Description

Obtains the parent graph to which the current subgraph belongs.

## Prototype

```c++
ConstGraphPtr GetParentGraph() const
```

## Parameters

None

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | ConstGraphPtr | Returns the parent graph pointer when the current Graph is a subgraph and a parent graph exists; returns `nullptr` when the Graph is invalid or has no parent graph. |

## Constraints

Ensure that the internal graph of Graph has been initialized before calling this API.
