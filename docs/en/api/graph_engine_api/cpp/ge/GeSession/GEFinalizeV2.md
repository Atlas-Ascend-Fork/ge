# GEFinalizeV2

<!-- md-trans-meta sourceCommit=6693584152164a17682ed389feb8e51961ab9533 translatedAt=2026-10-16T13:47:05.822Z pushedAt=2026-10-28T07:40:22.644Z nl=2 -->

## Header File/Library File

- Header file: \#include <ge/ge\_api\_v2.h\>
- Library file: libge\_runner\_v2.so

## Description

Exits GE and releases GE-related resources.

Within this API, a 2000 ms delay is added by default (the actual maximum delay can reach 2000 ms) to allow Device service logs to be sent back, ensuring that ERROR-level and EVENT-level logs are not lost. You can set the **ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT** environment variable to 0 (command example: **export ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT=0**) to remove this default delay.

For a detailed description of the **ASCEND\_LOG\_DEVICE\_FLUSH\_TIMEOUT** environment variable, see *[Environment Variable Reference](https://gitcode.com/cann/docs/blob/master/docs/en/env-vars/README.md)*.

## Prototype

```c++
Status GEFinalizeV2()
```

## Parameters

None

## Return Value

None

## Constraints

- After [GEInitializeV2](GEInitializeV2.md) succeeds, call this API to release resources once all GE work, including asynchronous tasks, has finished and before the process exits.
- Avoid calling this API from the destructor of a global or static object during process shutdown. GE may access singletons that have already been destroyed, which can cause the process to exit abnormally.
