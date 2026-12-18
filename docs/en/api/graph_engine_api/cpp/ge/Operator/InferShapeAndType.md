# InferShapeAndType

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:14:18.179Z pushedAt=2026-12-16T02:04:46.561Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File and Library File

- Header file: \#include <graph/operator.h\>
- Library file: libgraph.so

## Function Description

Infers the shape and DataType of the Operator output.

For the definition of DataType, see [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md).

## Prototype

```c++
graphStatus InferShapeAndType()
```

## Parameters

None

## Return Value

graphStatus type: Returns GRAPH\_SUCCESS on success; otherwise, returns GRAPH\_FAILED.

## Constraints

None
