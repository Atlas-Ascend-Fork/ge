# CustomOpCreatorRegister构造函数和析构函数

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/custom\_op.h\>
- 库文件：libgraph.so

## 功能说明

构造或销毁`CustomOpCreatorRegister`对象。该类为自定义算子创建器注册辅助类，用于静态注册算子类型、创建函数以及backend、priority、engine属性，支持`REG_AUTO_MAPPING_OP`、`REG_OP_BACKEND`和`REG_OP_WITH_PRIORITY`宏。未指定backend的构造函数默认注册到Device后端。

## 函数原型

- `CustomOpCreatorRegister(const AscendString &operator_type, const BaseOpCreator &op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, const BaseOpCreator &op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, OpRegistrationPriority priority, OpEngine engine, const BaseOpCreator &op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, const CustomOpCreateFunc op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, const CustomOpCreateFunc op_creator)`
- `CustomOpCreatorRegister(const AscendString &operator_type, OpBackend backend, OpRegistrationPriority priority, OpEngine engine, const CustomOpCreateFunc op_creator)`
- `~CustomOpCreatorRegister() = default`

原型区别：按创建器形态分两组——`BaseOpCreator`为std::function形态（注册宏传入算子类），`CustomOpCreateFunc`为函数指针形态；按参数分三档——仅指定算子类型（默认Device后端）、额外指定backend、额外指定注册优先级与引擎（`REG_OP_WITH_PRIORITY`宏必经形态）。

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| :----------- | :------: | :----------- |
| operator_type | 输入 | 算子类型名称。 |
| op_creator | 输入 | 算子创建器。`BaseOpCreator`为std::function形态；`CustomOpCreateFunc`为函数指针形态。 |
| backend | 输入 | 注册的后端，[OpBackend](../OpBackend.md)类型，未指定时默认注册到Device后端。 |
| priority | 输入 | 注册优先级，[OpRegistrationPriority](../OpRegistrationPriority.md)类型。 |
| engine | 输入 | 注册引擎，[OpEngine](../OpEngine.md)类型。 |

## 返回值说明

构造函数与析构函数无返回值。

## 约束说明

- 推荐通过`REG_AUTO_MAPPING_OP`、`REG_OP_BACKEND`、`REG_OP_WITH_PRIORITY`注册宏使用本类；直接构造时注册对象须为静态存储期。

## 调用示例

```c++
REG_OP_WITH_PRIORITY(MyCustomOp, "MyOp", ge::OpBackend::kDevice,
                     ge::OpRegistrationPriority::kTop, ge::OpEngine::kAiCore);
```
