# ConvertToListAscendString

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T06:40:23.231Z pushedAt=2026-12-16T02:04:46.493Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File

\#include <graph/operator\_reg.h\>

## Function Description

Defines a template function **ConvertToListAscendString** for converting string lists of different types into a list of the **AscendString** type.

## Prototype

```c++
template<typename T> std::vector<ge::AscendString> ConvertToListAscendString(T strs)
```

The following two specializations are supported:

- template<\> inline std::vector\<ge::AscendString\> ConvertToListAscendString\(std::vector\<std::string\> strs\)

    For a string list of the **std::vector\<std::string\>** type, first convert it to the **std::vector\<const char \*\>** type, and then perform the conversion.

- template<\> inline std::vector\<ge::AscendString\> ConvertToListAscendString\(std::vector\<ge::AscendString\> strs\)

    For a string list of the std::vector\<ge::AscendString\> type, the original list is returned directly.

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| strs | Input | String list to be converted. |

## Return Value

Returns the converted string list of the **AscendString** type.

## Constraints

None
