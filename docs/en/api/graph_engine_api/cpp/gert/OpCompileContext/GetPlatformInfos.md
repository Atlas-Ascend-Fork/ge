# GetPlatformInfos

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:26:05.053Z pushedAt=2026-12-16T02:04:46.583Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <exe\_graph/runtime/op\_compile\_context.h\>
- Library file: liblowering.so

## Function Description

Obtains the compile-time platform hardware information and optional supplementary information.

## Prototype

```c++
ge::graphStatus GetPlatformInfos(fe::PlatFormInfos &platform_info, fe::OptionalInfos& optional_infos) const
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| platform_info | Output | Used to store platform hardware information, including the SoC version, chip specifications, and so on. |
| optional_infos | Output | Used to store optional supplementary information. |

## Return Value

| Name | Type | Description |
| --- | --- | --- |
| - | graphStatus | GRAPH_SUCCESS(0): Success.<br>Other values: Failure. |

## Constraints

None
