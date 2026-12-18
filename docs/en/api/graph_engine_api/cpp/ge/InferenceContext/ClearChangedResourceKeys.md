# ClearChangedResourceKeys

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:10:48.403Z pushedAt=2026-12-16T02:04:46.556Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/inference\_context.h\>
- Library file: libgraph.so

## Function Description

Generally called by the framework.

After re-derivation is triggered by changed resources, call this API to clear the identifiers of the changed resources saved in **inference\_context**.

## Prototype

```c++
void ClearChangedResourceKeys()
```

## Parameters

None

## Return Value

None

## Constraints

None
