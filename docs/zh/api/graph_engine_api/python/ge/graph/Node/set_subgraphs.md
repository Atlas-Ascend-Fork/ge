# set\_subgraphs

## 产品支持情况

全量芯片支持。

## 功能说明

将列表中的计算图按顺序绑定到当前节点的一组子图槽位，并登记到根图。绑定数量由列表长度决定。

## 函数原型

```python
set_subgraphs(subgraph_ir_name: str, subgraphs: List[Graph]) -> None
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| --- | --- | --- |
| subgraph_ir_name | 输入 | 算子通过.DYNAMIC_GRAPH(name)声明的槽位组名称。 |
| subgraphs | 输入 | 要按顺序绑定的子图对象列表。 |

## 返回值说明

无

## 约束说明

- 传入的子图须尚未绑定，且名称在根图内唯一。
- 参数类型错误时抛出TypeError。槽位名称为空字符串或包含空字符（\x00）时抛出ValueError。绑定失败时抛出RuntimeError。

## 调用示例

```python
case_node = parent.find_node_by_name("case_node")
case_node.set_subgraphs("branches", [first_graph, second_graph])
```
