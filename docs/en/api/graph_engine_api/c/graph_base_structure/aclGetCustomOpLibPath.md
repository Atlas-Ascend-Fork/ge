# aclGetCustomOpLibPath

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:30:54.626Z pushedAt=2026-12-16T02:04:46.480Z nl=2 -->

## Applicable Products

See [Session API Applicable Products](../../cpp/ge/Session/overview.md).

## Header File

\#include <register/register\_base.h\>

## Function Description

Obtains the path of the custom operator library.

This API is called by the internal framework and is referred to as an **internal API**. You do not need to call internal APIs directly or pay attention to them.

## Prototype

```c
const char *aclGetCustomOpLibPath()
```

## Parameters

None

## Return Value

Returns the path of the custom operator library. Multiple paths are separated by colons and are already arranged in the order of operator priority set by the user, with higher-priority paths placed earlier.

For the priority setting of custom operators, see the "Programming Guide \> Appendix \> Engineering Operator Development \> Operator Dynamic Library Compilation" section in [Ascend C Operator Development Guide](https://gitcode.com/cann/asc-devkit/blob/9.3.0/docs/en/guide/index.md).

## Constraints

None

## Examples

```c
const char* path = aclGetCustomOpLibPath();
```
