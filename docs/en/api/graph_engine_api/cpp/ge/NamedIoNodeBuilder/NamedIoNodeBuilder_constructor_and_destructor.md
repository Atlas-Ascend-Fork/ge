# NamedIoNodeBuilder Constructor and Destructor

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:12:44.788Z pushedAt=2026-12-16T02:04:46.558Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/named\_io\_node\_builder.h\>
- Library file: **libgraph.so**, libgraph\_static.a

## Function Description

**NamedIoNodeBuilder** constructor, which creates a Builder object for constructing graph nodes based on input, output, and attribute names.

**NamedIoNodeBuilder** is intended for scenarios where graphs are constructed directly based on node input/output names. The caller can specify the input names, output names, attribute names, and related description information of a node instance. During construction, the operator IR definition registered through **REG\_OP** is matched based on the node type, and the input/output instance names and their orders are verified for compatibility with that definition. The corresponding graph node is then created.

## Prototype

```c++
explicit NamedIoNodeBuilder(Graph &graph)
~NamedIoNodeBuilder()
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graph | Input | The graph object to which the constructed node will be added. |

## Return Value

Returns an object of type **NamedIoNodeBuilder**.

## Constraints

- A **NamedIoNodeBuilder** object cannot be copy-constructed or assigned.
- The builder object should not be used again after a successful **Build**.
