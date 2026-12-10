# set\_output\_attr

## 产品支持情况

全量芯片支持。

## 功能说明

设置输出属性。

## 函数原型

```python
set_output_attr(attr_name: str, output_index: int, value: Any, *, attr_type: Optional[AttrValueType] = None) -> None
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| --- | --- | --- |
| attr_name | 输入 | 属性名称。 |
| output_index | 输入 | 输出索引。 |
| value | 输入 | 属性值，支持的类型见 [AttrValueType](../../AttrValueType.md)。 |
| attr_type | 输入 | 可选的列表类型。列表元素类型无法推断时需指定，例如写入空列表。 |

## 返回值说明

无

## 约束说明

- 如果参数类型不正确，抛出TypeError。
- 属性值类型不受支持，或无法推断列表类型时，抛出ValueError。
- 如果设置失败，抛出RuntimeError。
