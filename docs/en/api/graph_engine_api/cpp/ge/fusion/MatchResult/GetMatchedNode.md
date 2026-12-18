# GetMatchedNode

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:02:18.494Z pushedAt=2026-12-16T02:04:46.532Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/fusion/match\_result.h\>
- Library file: libge\_compiler.so

## Function Description

Obtains the matched target node based on the pattern node.

## Prototype

```c++
Status GetMatchedNode(const GNode &pattern_node, GNode &matched_node) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| pattern_node | Input | A Node in the Pattern Graph. |
| matched_node | Output | The matched Node. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | Status | **SUCCESS**: Matching succeeded.<br>**FAILED**: Matching failed. |

## Constraints

None
