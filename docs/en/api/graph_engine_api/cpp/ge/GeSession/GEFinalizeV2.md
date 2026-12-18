# GEFinalizeV2

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:03:38.270Z pushedAt=2026-12-16T02:04:46.536Z nl=2 -->

## Header File/Library File

- Header file: \#include <ge/ge\_api\_v2.h\>
- Library file: libge\_runner\_v2.so

## Function Description

Exits GE and releases GE-related resources.

Within this API, a 2000 ms delay is added by default (the actual maximum delay can reach 2000 ms) to allow Device service logs to be sent back, ensuring that ERROR-level and EVENT-level logs are not lost. You can set the **ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT** environment variable to 0 (command example: **export ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT=0**) to remove this default delay.

For details about the **ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT** environment variable, see [Environment Variable Reference](https://gitcode.com/cann/docs/blob/9.3.0/docs/en/env-vars/README.md).

## Prototype

```c++
Status GEFinalizeV2()
```

## Parameters

None

## Return Value

None

## Constraints

None
