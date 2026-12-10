# set\_attr

## 产品支持情况

全量芯片支持。

## 功能说明

设置算子上指定名称的属性值。

## 函数原型

```python
Operator.set_attr(name: str, value: object, *, attr_type: Optional[AttrValueType] = None) -> None
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| :--- | :--- | :--- |
| name | 输入 | 属性名称，类型为非空字符串。 |
| value | 输入 | 属性值，支持的类型见 [AttrValueType](../../AttrValueType.md)。 |
| attr_type | 输入 | 可选的列表类型。列表元素类型无法推断时需指定，例如写入空列表。 |

## 返回值说明

无。

## 约束说明

- 仅在回调执行期间可用，回调结束后调用会抛出`RuntimeError`。
- [`parse_operator`](../../onnx_plugin/OnnxPlugin/parse_operator.md)和[`decompose`](../../onnx_plugin/OnnxPlugin/decompose.md)回调中的source算子为只读对象，调用会抛出`RuntimeError`。
- `name`不是非空字符串时，抛出`TypeError`。
- 属性值类型不受支持，或无法推断列表类型时，抛出ValueError。
- 本接口不做属性名校验，属性名未在算子原型中声明时不报错，问题可能在后续图校验阶段才被发现。

## 调用示例

```python
target.set_attr("alpha", 1.0)
```
