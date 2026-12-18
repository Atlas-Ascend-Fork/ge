# IsEnableConstValueMatch

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:03:12.001Z pushedAt=2026-12-16T02:04:46.535Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/fusion/pattern\_matcher\_config.h\>
- Library file: libge\_compiler.so

## Function Description

Returns whether the Const value matching capability is enabled.

## Prototype

```c++
bool IsEnableConstValueMatch() const
```

## Parameters

None

## Return Value

Values of the bool type:

- If **true** is returned, the pattern matcher matches the values of the Tensors carried by the const/constant defined in the pattern during matching. A match is considered successful only when the values are equal.
- If **false** is returned, the Const on the node does not participate in matching.

## Constraints

The matching method is binary matching, which is a stricter matching method (for floating-point data types). If it does not meet expectations, disable this switch and handle the value validation logic in the Pass.
