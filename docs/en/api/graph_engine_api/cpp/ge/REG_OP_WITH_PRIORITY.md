# REG\_OP\_WITH\_PRIORITY

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T06:43:51.354Z pushedAt=2026-12-16T02:04:46.498Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: **\#include <graph/custom\_op.h\>**
- Library file: **libgraph.so**

## Function Description

You can additionally specify the registration priority and engine on the basis of [REG\_OP\_BACKEND](REG_OP_BACKEND.md) to register a custom operator implementation class to the specified operator type, backend, priority, and engine. The framework calls **REG\_OP\_WITH\_PRIORITY** at the very beginning of compilation to register custom operators. When multiple registries match the same operator type, the matching order is determined by [OpRegistrationPriority](OpRegistrationPriority.md).

## Prototype

```c++
REG_OP_WITH_PRIORITY(custom_op_class, op_type, backend, priority, engine)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| custom_op_class | Input | Custom operator implementation class. |
| op_type | Input | Name of the operator type to be registered. |
| backend | Input | Backend type of the custom operator, which is the enumeration class [OpBackend](./OpBackend.md). |
| priority | Input | Registration priority, which is the enumeration class [OpRegistrationPriority](./OpRegistrationPriority.md). |
| engine | Input | Registration engine, which is the enumeration class [OpEngine](./OpEngine.md). |

## Return Value

None

## Constraints

- Only one custom operator implementation can be registered for the same **op_type** and backend. The registration priority only determines the matching order when multiple registries match the same operator type, and is not used to coexist multiple implementations.

## Example

```c++
REG_OP_WITH_PRIORITY(MyCustomOp, "MyOp", ge::OpBackend::kDevice,
                     ge::OpRegistrationPriority::kTop, ge::OpEngine::kAiCore);
```
