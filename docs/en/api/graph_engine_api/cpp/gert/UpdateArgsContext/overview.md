# Overview

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T07:26:42.709Z pushedAt=2026-12-16T02:04:46.585Z nl=2 -->

A context for updating operator args, inherited from **EagerOpExecutionContext**.

Provides operators with the ability to obtain kernel args (parameter data pointers, sizes, and memory location information), mainly used for args memory management and address refresh scenarios of custom operators.

## Header File to Include

```c++
#include <exe_graph/runtime/update_args_context.h>
```

## Class Constraints

Inherited from **EagerOpExecutionContext**, it is a standard layout type and adds no member variables (its `sizeof` is the same as that of the base class, guaranteed by a compile-time **static_assert**).

## Public Member Functions

```c++
const KernelArgs *GetKernelArgs(Placement placement, size_t index) const
```

For details, see [GetKernelArgs](GetKernelArgs.md).
