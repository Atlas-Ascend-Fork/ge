# FindNodeByName

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/graph.h\>
- 库文件：libgraph.so

## 功能说明

根据节点名称查找Graph中的GNode。

## 函数原型

```c++
GNodePtr FindNodeByName(const AscendString &node_name) const
```

## 参数说明

| 参数名 | 输入/输出 | 说明 |
| --- | --- | --- |
| node_name | 输入 | 要查找的节点名称。 |

## 返回值说明

| 参数名 | 类型 | 说明 |
| --- | --- | --- |
| - | GNodePtr | 找到目标节点时返回节点指针；Graph无效或未找到目标节点时返回`nullptr`。 |

## 约束说明

调用前应确保Graph内部图已经初始化。
