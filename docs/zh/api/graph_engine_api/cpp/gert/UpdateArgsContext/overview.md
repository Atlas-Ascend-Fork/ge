# 简介

用于更新算子args的上下文环境，继承自EagerOpExecutionContext。

为算子提供获取kernel args（参数数据指针、大小与内存位置信息）的能力，主要用于自定义算子的args内存管理与地址刷新场景。

## 需要包含的头文件

```c++
#include <exe_graph/runtime/update_args_context.h>
```

## 类约束

继承自EagerOpExecutionContext，为标准布局（standard layout）类型，且不新增成员变量（`sizeof`与基类一致，编译期static_assert保证）。

## Public成员函数

```c++
const KernelArgs *GetKernelArgs(Placement placement, size_t index) const
```

详细说明见[GetKernelArgs](GetKernelArgs.md)。
