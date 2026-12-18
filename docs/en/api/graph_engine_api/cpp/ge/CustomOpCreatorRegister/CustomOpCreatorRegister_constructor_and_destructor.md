# CustomOpCreatorRegister Constructor and Destructor

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T06:54:21.007Z pushedAt=2026-12-16T02:04:46.514Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <graph/custom\_op.h\>
- Library file: libgraph.so

## Function Description

Constructs or destroys a `CustomOpCreatorRegister` object. This class is a helper class for custom operator creator registration, used to statically register the operator type, creation function, and backend, priority, and engine attributes. It supports the `REG_AUTO_MAPPING_OP`, `REG_OP_BACKEND`, and `REG_OP_WITH_PRIORITY` macros. Constructors that do not specify a backend are registered to the device backend by default.

## Prototype

- `CustomOpCreatorRegister(const AscendString &operator_type, const BaseOpCreator &op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, const BaseOpCreator &op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, OpRegistrationPriority priority, OpEngine engine, const BaseOpCreator &op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, const CustomOpCreateFunc op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, const CustomOpCreateFunc op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, OpRegistrationPriority priority, OpEngine engine, const CustomOpCreateFunc op_creator)`
- `~CustomOpCreatorRegister() = default`

Prototype differences: The constructors are divided into two groups by creator form. `BaseOpCreator` is in the form of std::function (the registration macro passes in the operator class), and `CustomOpCreateFunc` is in the form of a function pointer. They are also divided into three tiers by parameters: specifying only the operator type (defaulting to the device backend), additionally specifying the backend, and additionally specifying the registration priority and engine (the form required by the `REG_OP_WITH_PRIORITY` macro).

## Parameters

| Parameter | Input/Output | Description |
| :----------- | :------: | :----------- |
| operator_type | Input | Operator type name. |
| op_creator | Input | Operator creator. `BaseOpCreator` is in the form of std::function; `CustomOpCreateFunc` is in the form of a function pointer. |
| backend | Input | Backend to be registered, of the [OpBackend](../OpBackend.md) type. If not specified, it is registered to the device backend by default. |
| priority | Input | Registration priority, of the [OpRegistrationPriority](../OpRegistrationPriority.md) type. |
| engine | Input | Registration engine, of the [OpEngine](../OpEngine.md) type. |

## Return Value

The constructor and destructor have no return value.

## Constraints

- It is recommended to use this class through the `REG_AUTO_MAPPING_OP`, `REG_OP_BACKEND`, and `REG_OP_WITH_PRIORITY` registration macros. When constructing directly, the registered object must have static storage duration.

## Example

```c++
REG_OP_WITH_PRIORITY(MyCustomOp, "MyOp", ge::OpBackend::kDevice,
                     ge::OpRegistrationPriority::kTop, ge::OpEngine::kAiCore);
```
