# 简介

`ResourceUsageContext`是Python自定义算子在[declare_resource_usage](../declare_resource_usage.md)回调中使用的资源申报上下文，由[get_resource_usage_ctx](../get_resource_usage_ctx.md)返回。用户不能直接构造此对象。

该对象由native层提供，是仅在当前`declare_resource_usage`回调内有效的借用视图。回调返回或抛出异常后，该对象会失效，再次访问会抛出`RuntimeError`。

通过该对象可以上报本节点在运行期将请求的辅流key列表，框架按key在模型级求并集去重后计入流数量观测值。输入、输出和属性由框架按Ascend IR算子原型组装为回调实参，因此上下文上的tensor与属性查询接口属桥接层内部接口，不对外提供；需要读取编译期静态shape、format或dtype时直接使用回调入参的`Tensor`。

资源申报发生在**图编译阶段**，不涉及任何设备操作。同一算子实例会被逐节点串行回调，实现必须可重入、无跨节点副作用。
