# IMPLEMT\_COMMON\_INFERFUNC

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T06:40:41.851Z pushedAt=2026-12-16T02:04:46.493Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File

\#include <graph/operator\_reg.h\>

## Function Description

Encapsulates the operator's **Common\_InferShape** function.

Unlike [IMPLEMT\_INFERFUNC](IMPLEMT_INFERFUNC.md), this function automatically creates an object op of the **Operator** class, so that the [Operator](./Operator/overview.md) API can be called directly to implement **InferShape**. If the **InferShape** method is generic and can be called by the prototype implementations of multiple operators, this API can be selected for the implementation.

## Prototype

```c++
IMPLEMT_COMMON_INFERFUNC(func_name)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| func_name | Input | **InferShape** function name, user-defined. |

## Return Value

None

## Constraints

None
