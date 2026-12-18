# OperatorCreatorRegister Constructor and Destructor

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:14:47.569Z pushedAt=2026-12-16T02:04:46.562Z nl=2 -->

## Header File

\#include <graph/operator\_factory.h\>

## Function Description

Constructor and destructor of OperatorCreatorRegister.

## Prototype

> [!NOTE]
> APIs with the string data type will be deprecated in later versions. Use APIs with a non-string data type instead.

```c++
OperatorCreatorRegister(const std::string &operator_type, OpCreator const &op_creator)
OperatorCreatorRegister(const char_t *const operator_type, OpCreatorV2 const &op_creator)
~OperatorCreatorRegister() = default
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| operator_type | Input | Operator type. |
| op_creator | Input | Operator constructor. |

## Return Value

The OperatorCreatorRegister constructor returns an object of the OperatorCreatorRegister type.

## Constraints

This operator registration API registers an operator prototype. It is referenced by other header files and is generally not called directly by operator developers.
