# GetParentNode

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/graph.h\>
- 库文件：libgraph.so

## 功能说明

获取当前子图在父图中对应的父节点。

## 函数原型

```c++
GNodePtr GetParentNode() const
```

## 参数说明

无

## 返回值说明

| 参数名 | 类型 | 说明 |
| --- | --- | --- |
| - | GNodePtr | 当前Graph是子图且存在父节点时返回父节点指针；Graph无效或没有父节点时返回`nullptr`。 |

## 约束说明

调用前应确保Graph内部图已经初始化。
