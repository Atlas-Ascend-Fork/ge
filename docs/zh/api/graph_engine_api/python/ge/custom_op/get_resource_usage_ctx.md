# get\_resource\_usage\_ctx

## 产品支持情况

全量芯片支持。

## 功能说明

获取当前[declare_resource_usage](declare_resource_usage.md)回调的资源申报上下文。通过返回的`ResourceUsageContext`可以上报本节点运行期将请求的辅流key列表。

## 函数原型

```python
get_resource_usage_ctx() -> ResourceUsageContext
```

## 参数说明

无

## 返回值说明

| 类型 | 说明 |
| :--- | :--- |
| ResourceUsageContext | 当前回调的资源申报上下文借用视图。 |

## 约束说明

- 此接口只能在当前`declare_resource_usage`回调内调用。回调外调用抛出`RuntimeError`。
- `ResourceUsageContext`是借用对象，仅在当前回调内有效。回调返回或抛出异常后失效，再次访问抛出`RuntimeError`。
- 当前资源申报上下文的绑定默认不会传播到新线程。不要跨线程使用此借用对象。
- 在回调线程中，回调结束前可通过`contextvars.copy_context()`创建的副本调用此接口。副本不会延长借用对象的生命周期；回调结束后，通过副本调用此接口仍会抛出`RuntimeError`。
- 输入、输出和属性由框架按Ascend IR算子原型组装为`declare_resource_usage`的实参，因此上下文上的tensor与属性查询接口属桥接层内部接口，不对外提供。需要读取编译期静态shape、format或dtype时，直接使用回调入参的`Tensor`。

## 调用示例

```python
from ge.custom_op import get_resource_usage_ctx


def declare_resource_usage(self, x, y, z) -> None:
    ctx = get_resource_usage_ctx()
    ctx.report_attached_stream(["my_aux"])
```
