# report\_attached\_stream

## 产品支持情况

全量芯片支持。

## 功能说明

上报本节点在运行期将请求的辅流key列表，供GE在编译期统计辅流资源用量。

- 框架对同一模型内所有节点上报的key求**并集去重**，把去重后的数量写入模型属性，并计入编译结果摘要的流数量观测值。因此多个节点上报相同key是预期用法，不会重复计数。
- 上报的key应与[execute](../execute.md)中传给`EagerOpExecutionContext.request_attached_stream`的key一致。框架不校验二者的一致性，建议用同一常量定义key并在两处引用。
- 动静拆分产生多个子模型时，各子模型的统计值**求和不去重**后聚合到根模型，因为各执行实例独立建流，跨子模型的同名key不共享物理流。
- key原文只在编译窗口内驻留，**不会持久化**到OM；OM中只保存去重后的数量。

## 函数原型

```python
report_attached_stream(keys: Sequence[str]) -> None
```

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| :--- | :--- | :--- |
| keys | 输入 | 本节点运行期将请求的辅流key列表，类型为`Sequence[str]`。每个元素都不能为空字符串。列表内容会被复制，框架不持有调用方容器。 |

## 返回值说明

无。上报失败时抛出异常并使编译失败。

## 约束说明

- 此方法只能在当前`declare_resource_usage`回调内调用，上下文失效后调用抛出`RuntimeError`。
- `keys`中存在空字符串时抛出`ValueError`。即使回调捕获并忽略该异常，编译仍会失败。
- `keys`不是字符串序列时抛出`TypeError`。
- 底层上报失败时抛出`RuntimeError`，并使编译失败。
- **不得在Python侧缓存或合并已上报的key**：去重由框架在模型级完成，同一算子实例会被逐节点串行回调且按算子类型全局共享，任何缓存都会破坏可重入契约。
- 动态shape场景下若无法确认本节点运行期使用的具体key列表，应上报**所有可能情况**的key。框架按并集统计，此时统计值大于等于实际值，属预期的保守方向。
- 统计值是**观测值**，不是配额，也不是资源预留承诺。不使用本接口的模型不写入该属性，模型产物保持不变。
- 声明式算子（同时实现[declare_launch_args](../declare_launch_args.md)）不会触发本回调：声明式辅流已按唯一key数精确计入流数量，重复统计会造成双计。
- `CANN-FMK-`是框架内部使用的辅流key前缀，用户自定义算子应避免以该前缀命名key。该前缀仅为命名约定，框架不做拦截。

## 调用示例

```python
from ge.custom_op import get_resource_usage_ctx

_AUX_KEY = "my_aux"


def declare_resource_usage(self, x, y, z) -> None:
    get_resource_usage_ctx().report_attached_stream([_AUX_KEY])
```

按shape分档申报多个key：

```python
def declare_resource_usage(self, x, y, z) -> None:
    # 存在未知维度或未知秩时，申报两个分支的 key 并集
    if any(dim < 0 for dim in x.storage_shape.dims):
        keys = ["aux-large", "aux-copy", "aux-small"]
    else:
        keys = ["aux-large", "aux-copy"] if x.shape_size > (1 << 20) else ["aux-small"]
    get_resource_usage_ctx().report_attached_stream(keys)
```
