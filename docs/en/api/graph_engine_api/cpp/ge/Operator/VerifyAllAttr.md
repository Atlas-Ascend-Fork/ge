# VerifyAllAttr

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:14:28.611Z pushedAt=2026-12-16T02:04:46.562Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File and Library File

- Header file: \#include <graph/operator.h\>
- Library file: libgraph.so

## Function Description

Based on the value of `disable_common_verifier`, validates whether the attributes in the operator are valid and whether the operator's inputs and outputs are valid.

## Prototype

```c++
graphStatus VerifyAllAttr(bool disable_common_verifier = false)
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| disable_common_verifier | Input | When set to false, only the validity of attributes is verified. When set to true, the validity of all inputs and outputs of the Operator is additionally verified.<br>The default value is false. |

## Return Value

graphStatus type: Returns GRAPH\_SUCCESS if the derivation succeeds; otherwise, returns GRAPH\_FAILED.

## Constraints

None
