# SetName

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <graph/gnode.h\>
- 库文件：libgraph.so

## 功能说明

设置算子名字。

## 函数原型

```c++
graphStatus SetName(const ge::AscendString &name)
```

## 参数说明

| 参数名 | 输入/输出 | 说明 |
| --- | --- | --- |
| name | 输入 | 设置算子名字。 |

## 返回值说明

| 返回值 | 类型 | 说明 |
| --- | --- | --- |
| - | graphStatus | GRAPH_SUCCESS(0)：成功。<br>其他值：失败。 |

## 约束说明

- 节点名在图内必须唯一，重名可能破坏按名寻址（图拷贝、边重连、dump路由）。
- 在融合Pass的Replacement图中设置的名字仅作为基名：替换入图时节点名为“设置名_start_<被替换子图首节点名>\_end_<被替换子图尾节点名>”，若与图中已有节点重名，GE会追加计数后缀。
