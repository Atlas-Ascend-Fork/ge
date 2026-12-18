# CaptureTensor

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:02:48.944Z pushedAt=2026-12-16T02:04:46.533Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/fusion/pattern.h\>
- Library file: libge\_compiler.so

## Function Description

Captures a Tensor in a Pattern so that it can be obtained in order in [MatchResult](../MatchResult/MatchResult.md).

Captures the output of a node so that it can be quickly obtained from MatchResult by the index used at capture time. You can then retrieve the tensor description from MatchResult for verification.

## Prototype

```c++
Pattern &CaptureTensor(const NodeIo &node_output)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| node_output | Input | Source of the Tensor, that is, an output of a Node.<br>Because **node_output** can uniquely identify a Tensor in a graph, **node_output** is commonly used to refer to a Tensor. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | Pattern & | Reference to Pattern for convenient chained calls. |

## Constraints

None
