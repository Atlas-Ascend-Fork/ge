# ToAscendString

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:02:41.049Z pushedAt=2026-12-16T02:04:46.533Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/fusion/match\_result.h\>
- Library file: libge\_compiler.so

## Function Description

Serializes a MatchResult object into a string.

## Prototype

```c++
AscendString ToAscendString() const
```

## Parameters

None

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | AscendString | Describes the pattern name of the MatchResult and the correspondence between Pattern Node and Match Node names in the form of a string. |

## Constraints

None
