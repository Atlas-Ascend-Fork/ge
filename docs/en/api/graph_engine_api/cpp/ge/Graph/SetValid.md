# SetValid

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/graph.h\>
- Library file: libgraph.so

## Description

Initializes the internal graph of Graph so that the Graph object enters the valid state. If the Graph object is already valid, repeated calls do not change the graph state.

## Prototype

```c++
graphStatus SetValid()
```

## Parameters

None

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | graphStatus | GRAPH_SUCCESS: The internal graph is initialized successfully, or the Graph object is already valid.<br>Other values: The internal graph fails to be initialized. |

## Constraints

- The caller should use a Graph object constructed with a name.
- This API initializes an empty internal graph. A Graph object that has completed initialization through `SetInputs` or other graph construction APIs can call this API repeatedly.
