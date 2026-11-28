# declare\_resource\_usage

## 产品支持情况

全量芯片支持。

## 功能说明

Python自定义算子的资源申报回调。将实现类通过[register_op_impl](register_op_impl.md)注册并提供可调用的`declare_resource_usage`方法后，GE根据Ascend IR算子原型组装输入、输出和属性参数，并在**图编译阶段**按节点调用该方法，用于申报本节点在运行期将请求的资源。

当前支持的申报内容是运行期将请求的辅流key列表：回调内通过[get_resource_usage_ctx](get_resource_usage_ctx.md)获取`ResourceUsageContext`，调用[report_attached_stream](ResourceUsageContext/report_attached_stream.md)上报key。GE对同一模型内所有节点上报的key求并集去重，把数量写入模型属性，并计入编译结果摘要的流数量观测值。

未实现该方法的算子不参与统计，其运行期资源不计入统计值，编译与执行不受影响。

## 函数原型

```python
def declare_resource_usage(self, input_0, ..., output_0, ..., *, attr_0, ...) -> None
```

上面的参数名仅表示参数位置。实际参数数量和属性名称由算子的Ascend IR算子原型决定。

## 参数说明

GE按Ascend IR算子原型绑定参数，顺序与[declare_launch_args](declare_launch_args.md)一致：

| 参数 | 绑定规则 |
| :--- | :--- |
| 输入参数 | 位于参数列表前部。required input传入`Tensor`，optional input传入`Optional[Tensor]`，dynamic input传入`List[Tensor]`。 |
| 输出参数 | 位于所有输入参数之后。required output传入`Tensor`，dynamic output传入`List[Tensor]`。 |
| 属性参数 | 位于所有输入、输出参数之后，必须使用keyword-only参数；参数名称、顺序和类型与Ascend IR算子原型一致。 |

参数类型由Ascend IR算子原型决定。参数提供类型注解时，注解必须与对应的输入、输出或属性类型一致。此处传入的`Tensor`用于读取编译期静态shape、format和dtype，不含运行期数据。

## 返回值说明

无。必须声明`-> None`返回注解，且实际返回值必须为`None`；返回其他值时抛出`TypeError`并使编译失败。

## 约束说明

- `declare_resource_usage`只能以schema-bound形式使用。算子必须存在Ascend IR算子原型；否则在校验或调用时抛出`RuntimeError`。
- 回调不得声明可变位置参数或可变关键字参数。输入、输出和属性的数量、顺序或属性名称不匹配时，抛出`TypeError`。
- 回调返回值必须为`None`，并且必须声明`-> None`返回注解。
- **实现必须可重入、无跨节点副作用**：同一个算子实例会被逐节点串行回调，且该实例按算子类型全局共享（同类型的全部节点、全部模型与执行器共用一个实例）。因此不得在回调中写入实例状态，也不得依赖调用顺序。
- **不得在回调中缓存上报过的key**：去重由框架在模型级完成，Python侧任何缓存或合并都会破坏"逐节点可重入"契约。
- 实现该方法的类必须同时提供device后端的`execute`（即Eager算子）。只申报不执行的算子，其统计值永远不会兑现为真实建流，属误用；[register_op_impl](register_op_impl.md)在注册时即抛出`TypeError`并指明类名。
- 声明式算子（同时实现[declare_launch_args](declare_launch_args.md)）即使实现了本方法也**不会被回调**：声明式辅流已按唯一key数精确计入流数量，重复统计会造成双计。
- `get_resource_usage_ctx()`只能在当前同步`declare_resource_usage`回调内调用。返回的`ResourceUsageContext`及其派生的借用对象只能在当前回调内使用，回调返回或抛出异常后失效。
- 上报空key会使编译失败。
- 动态shape场景下若无法确认本节点运行期使用的具体key列表，应上报**所有可能情况**的key；框架按并集统计，此时统计值大于等于实际值，属预期的保守方向。
- 统计值是**观测值**，不是配额，也不是资源预留承诺。

## 调用示例

```python
from ge.custom_op import get_execute_ctx, get_resource_usage_ctx, register_op_impl
from ge.runtime import Tensor

# 建议用同一常量定义 key，并在 execute 与 declare_resource_usage 两处引用，
# 保证编译期申报值与运行期实际申请的辅流一致
_AUX_KEY = "my_aux"


@register_op_impl(op_type="MyEagerOp")
class MyEagerOp:
    def execute(self, x: Tensor, y: Tensor) -> None:
        ctx = get_execute_ctx()
        aux_stream = ctx.request_attached_stream(_AUX_KEY)
        ...

    def declare_resource_usage(self, x: Tensor, y: Tensor, z: Tensor) -> None:
        get_resource_usage_ctx().report_attached_stream([_AUX_KEY])
```

按shape分档申报（动态shape场景）：

```python
def declare_resource_usage(self, x: Tensor, y: Tensor, z: Tensor) -> None:
    # 存在未知维度或未知秩时，编译期无法分档，申报运行期所有可能的 key
    if any(dim < 0 for dim in x.storage_shape.dims):
        keys = ["aux-large", "aux-small"]
    else:
        keys = ["aux-large"] if x.shape_size > (1 << 20) else ["aux-small"]
    get_resource_usage_ctx().report_attached_stream(keys)
```
