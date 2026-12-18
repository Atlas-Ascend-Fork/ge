# VerifyFuncRegister Constructor and Destructor

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:22:51.787Z pushedAt=2026-12-16T02:04:46.577Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File

\#include <graph/operator\_factory.h\>

## Function Description

**VerifyFuncRegister** constructor and destructor.

## Prototype

Note: APIs whose data type is string will be deprecated in later versions. Use APIs whose data type is not string instead.

```c++
VerifyFuncRegister(const std::string &operator_type, const VerifyFunc &verify_func)
VerifyFuncRegister(const char_t *const operator_type, const VerifyFunc &verify_func)
~VerifyFuncRegister() = default
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| operator_type | Input | Operator type. |
| verify_func | Input | Operator verify function. |

## Return Value

The **VerifyFuncRegister** constructor returns an object of the **VerifyFuncRegister** type.

## Constraints

This is the operator verifyFunc function registration API. It is referenced by other header files and is generally not called directly by operator developers.
