# GetOutputDtypes

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <ge/ge\_graph\_compile\_summary.h\>
- 库文件：libge\_compiler.so

## 功能说明

该接口只适用于静态Shape图，获取整个编译图的输出Dtypes。

## 函数原型

```c++
Status GetOutputDtypes(std::vector<ge::DataType> &dtypes) const
```

## 参数说明

| 参数名 | 输入/输出 | 说明 |
| --- | --- | --- |
| dtypes | 输出 | ge::DataType中的类型。 |

## 返回值说明

| 返回值 | 类型 | 说明 |
| --- | --- | --- |
| - | Status | - SUCCESS：接口调用成功。<br>  - FAILED：接口调用失败。 |

## 约束说明

无
