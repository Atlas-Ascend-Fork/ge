# REG\_OP\_WITH\_PRIORITY

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/custom\_op.h\>
- 库文件：libgraph.so

## 功能说明

开发人员可以在[REG\_OP\_BACKEND](REG_OP_BACKEND.md)基础上额外指定注册优先级与引擎，将自定义算子实现类注册到指定的算子类型、后端、优先级和引擎，由框架在编译最开始调用REG\_OP\_WITH\_PRIORITY进行自定义算子注册。多个注册器匹配同一算子类型时，按[OpRegistrationPriority](OpRegistrationPriority.md)决定匹配顺序。

## 函数原型

```c++
REG_OP_WITH_PRIORITY(custom_op_class, op_type, backend, priority, engine)
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| --- | --- | --- |
| custom_op_class | 输入 | 自定义算子实现类。 |
| op_type | 输入 | 注册的算子类型名称。 |
| backend | 输入 | 自定义算子后端类型，为枚举类[OpBackend](./OpBackend.md)。 |
| priority | 输入 | 注册优先级，为枚举类[OpRegistrationPriority](./OpRegistrationPriority.md)。 |
| engine | 输入 | 注册引擎，为枚举类[OpEngine](./OpEngine.md)。 |

## 返回值说明

无。

## 约束说明

- 同一个op_type、backend下只能注册一个自定义算子实现；注册优先级仅在多个注册器匹配同一算子类型时决定命中顺序，不用于并存多个实现。

## 调用示例

```c++
REG_OP_WITH_PRIORITY(MyCustomOp, "MyOp", ge::OpBackend::kDevice,
                     ge::OpRegistrationPriority::kTop, ge::OpEngine::kAiCore);
```
