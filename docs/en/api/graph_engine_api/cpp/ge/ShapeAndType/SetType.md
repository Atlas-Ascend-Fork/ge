# SetType

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:21:07.397Z pushedAt=2026-12-16T02:04:46.574Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/inference\_context.h\>
- Library file: libgraph.so

## Function Description

Sets the **DataType** of the **ShapeAndType** class.

## Prototype

```c++
void SetType(DataType data_type)
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| data_type | Input | Target DataType to set. For details about the type, see [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md). |

## Return Value

None

## Constraints

None
