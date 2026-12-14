# set\_subgraph

## 产品支持情况

全量芯片支持。

## 功能说明

将一张独立的计算图绑定到当前节点的指定子图槽位，并登记到根图。

## 函数原型

```python
set_subgraph(subgraph_ir_name: str, subgraph: Graph) -> None
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| --- | --- | --- |
| subgraph_ir_name | 输入 | 算子通过.GRAPH(name)声明的槽位名称。 |
| subgraph | 输入 | 要绑定的子图对象。 |

## 返回值说明

无

## 约束说明

- 子图须尚未绑定，且名称在根图内唯一。
- 参数类型错误时抛出TypeError。槽位名称为空字符串或包含空字符（\x00）时抛出ValueError。绑定失败时抛出RuntimeError。

## 调用示例

```python
if_node = parent.find_node_by_name("if_node")
if_node.set_subgraph("then_branch", branch_graph)
```
