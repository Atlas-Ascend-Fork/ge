# GetCapturedTensor

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:02:01.980Z pushedAt=2026-12-16T02:04:46.531Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/fusion/match\_result.h\>
- Library file: libge\_compiler.so

## Function Description

Obtains the corresponding **Node output** in the match based on the index captured in the **Pattern**.

## Prototype

```c++
Status GetCapturedTensor(size_t capture_idx, NodeIo &node_output) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| capture_idx | Input | Captured index ID. |
| node_output | Output | Matched tensor. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | Status | **SUCCESS**: Success.<br>**FAILED**: Failure. |

## Constraints

None
