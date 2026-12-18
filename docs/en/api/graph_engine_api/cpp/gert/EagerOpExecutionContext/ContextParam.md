# ContextParam

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:23:14.690Z pushedAt=2026-12-16T02:04:46.579Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <exe\_graph/runtime/eager\_op\_execution\_context.h\>
- Library file: liblowering.so

## Function Description

Enumeration of context interaction parameters between GE and custom operators, used as the query key of the [`GetContextValue`](GetContextValue.md) API. The runtime and compilation contexts are shared. Parameters are uniformly valued by numeric semantics: Boolean parameters take the value 0 or 1, and numeric parameters take the corresponding value.

## Enum Definition

```c++
enum class ContextParam : uint32_t
```

## Enum Value Description

| Enum Value | Semantics |
| --- | --- |
| kStaticModel | Whether the operator runs in a static graph (including static subgraphs with dynamic shapes). The value is 0 or 1. |
| kAddressRefreshEnabled | Whether the output address of the current execution needs to be refreshed. The value is 0 or 1. |
| kGraphId | The graph id of the root graph to which the current model belongs. It always takes the value of the root graph and is not affected by subgraphs. |
| kNodeId | The node id of the current operator node within the graph, which is unique within the graph. |
| kVectorCoreNum | The number of vector cores available to the current operator node. If the operator attribute is not configured, it falls back in the order of global option > platform default. If none of the sources is available, the query fails. |
| kAiCoreNum | The number of AI Cores available to the current operator node. If the operator attribute is not configured, it falls back in the order of global option > platform default. If none of the sources is available, the query fails. |
| kAiCpuNum | Number of AI CPU cores available to the current operator node. The query fails if it is not configured or fails to be obtained. |
| kNum | Reserved and not used as a query key. |

## Constraints

- The enumeration values are valid within the custom operator context callbacks (`Execute`/`Compile`). For the specific supported subset, see the corresponding `GetContextValue` documentation. Adding a new parameter only requires adding an enumeration value without changing the API signature.
