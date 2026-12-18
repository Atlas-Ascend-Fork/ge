# OpRegistrationPriority

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T06:41:16.503Z pushedAt=2026-12-16T02:04:46.495Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: **\#include <graph/custom\_op.h\>**
- Library file: **libgraph.so**

## Function Description

Enumeration of custom operator registration priorities. It is used with the `REG_OP_WITH_PRIORITY` macro and the five-parameter constructor of [`CustomOpCreatorRegister`](CustomOpCreatorRegister/CustomOpCreatorRegister_constructor_and_destructor.md) that specifies the priority parameter, to control the matching order among multiple registrars for operators of the same type.

## Enumeration Definition

```c++
enum class OpRegistrationPriority : uint32_t {
  kTop = 0,
  kBottom = 1,
};
```

## Enum Value Description

| Enum Value | Value | Description |
| :----------- | :------: | :----------- |
| kTop | 0 | High priority: matched first when multiple registrars match the same operator type. |
| kBottom | 1 | Low priority: matched only when no high-priority registrar matches. |

## Constraints
