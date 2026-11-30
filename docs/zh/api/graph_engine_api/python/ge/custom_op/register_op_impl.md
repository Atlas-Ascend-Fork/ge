# register\_op\_impl

## 产品支持情况

全量芯片支持。

## 功能说明

注册Python自定义算子实现类。支持实现`execute`、`compile`、`declare_launch_args`、成对的`serialize`/`deserialize`和`declare_resource_usage`方法，这些方法可以组合使用。

## 函数原型

```python
register_op_impl(*, op_type: str) -> callable
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| :--- | :--- | :--- |
| op_type | 输入 | 自定义算子类型。必须是非空字符串，且在实现注册表中唯一。 |

## 约束说明

- 注册的实现类必须是具体类，并且至少实现一个受支持的方法。具体回调约束参见[execute](execute.md)、[compile](compile.md)、[declare_launch_args](declare_launch_args.md)和[declare_resource_usage](declare_resource_usage.md)。
- `execute`、`compile`、`declare_launch_args`和`declare_resource_usage`必须以类方法形式定义在实现类上，且必须可调用。其中`compile`与`declare_resource_usage`采用**严格发现**：类上显式定义了同名属性但不是可调用对象时，注册即抛出`TypeError`；`declare_launch_args`保留历史的宽松发现行为，非可调用对象仅被忽略。
- 实现`declare_resource_usage`的类必须同时提供device后端的`execute`。只申报资源而不执行的算子，其统计值永远不会兑现为真实建流，属误用，注册时被拒绝。
- `op_type`不合法、注册的实现类不是具体类、实现类未提供受支持的方法，或实现了`declare_resource_usage`却未提供device后端的`execute`时，抛出`TypeError`。`op_type`重复注册发生冲突时，抛出`ValueError`。
- `serialize`和`deserialize`必须成对声明在实现类自身，从基类继承的同名方法不参与识别。只声明其中一个时，抛出`TypeError`，错误信息包含算子类型和缺失方法名。

## 调用示例

```python
from ge.custom_op import get_execute_ctx, register_op_impl
from ge.runtime import Tensor


@register_op_impl(op_type="AddCustom")
class AddCustom:
    def execute(self, x: Tensor, y: Tensor) -> None:
        ctx = get_execute_ctx()
        output = ctx.malloc_output_tensor(0, x.shape, x.format, x.data_type)
        # 使用x、y、output和ctx.get_stream()发起当前算子的执行。
```
