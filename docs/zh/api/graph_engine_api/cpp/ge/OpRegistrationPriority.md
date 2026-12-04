# OpRegistrationPriority

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/custom\_op.h\>
- 库文件：libgraph.so

## 功能说明

自定义算子注册优先级枚举，用于`REG_OP_WITH_PRIORITY`宏与[`CustomOpCreatorRegister`](CustomOpCreatorRegister/CustomOpCreatorRegister_constructor_and_destructor.md)指定优先级参数的5参构造函数，控制同类型算子多注册器之间的匹配顺序。

## 枚举定义

```c++
enum class OpRegistrationPriority : uint32_t {
  kTop = 0,
  kBottom = 1,
};
```

## 枚举值说明

| 枚举值 | 数值 | 描述 |
| :----------- | :------: | :----------- |
| kTop | 0 | 高优先级：多个注册器匹配同一算子类型时优先命中。 |
| kBottom | 1 | 低优先级：仅在高优先级注册器均不匹配时命中。 |

## 约束说明

无
