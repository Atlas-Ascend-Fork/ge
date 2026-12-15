# SetValid

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/graph.h\>
- 库文件：libgraph.so

## 功能说明

初始化Graph内部图，使Graph对象进入有效状态。Graph对象已经有效时，重复调用不会改变图状态。

## 函数原型

```c++
graphStatus SetValid()
```

## 参数说明

无

## 返回值说明

| 参数名 | 类型 | 说明 |
| --- | --- | --- |
| - | graphStatus | GRAPH_SUCCESS：内部图初始化成功，或Graph对象已经有效。<br>其他：内部图初始化失败。 |

## 约束说明

- 调用方应使用已通过名称构造的Graph对象。
- 该接口用于初始化空的内部图；通过`SetInputs`或其他构图接口完成初始化的Graph对象可重复调用此接口。
