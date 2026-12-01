# GetKernelArgs

## 产品支持情况

全量芯片支持。

## 头文件/库文件

- 头文件：\#include <exe\_graph/runtime/update\_args\_context.h\>
- 库文件：liblowering.so

## 功能说明

获取指定内存位置和索引的kernel args（参数数据指针、大小与内存位置信息），供自定义算子在args内存管理与地址刷新场景使用。与[`MallocReadOnlyDevArgs`](../EagerOpExecutionContext/MallocReadOnlyDevArgs.md)配合使用：先通过该接口申请args，再通过本接口按申请顺序获取。

## 函数原型

const KernelArgs \*GetKernelArgs(Placement placement, size\_t index) const

## 参数说明

| 参数名 | 输入/输出 | 描述 |
| :----------- | :------: | :----------- |
| placement | 输入 | 内存位置。`kPlacementHost`：获取host args；`kPlacementDevice`：获取device args。 |
| index | 输入 | args索引，取值范围[0, N)，N为已通过`MallocReadOnlyDevArgs`申请的args数量；与申请顺序对应（首次申请对应index 0，后续依次递增）。 |

## 返回值说明

只读[KernelArgs](../KernelArgs.md)指针；失败返回nullptr。

## 约束说明

- 返回值为只读指针，算子不得通过其修改args数据。

## 调用示例

```c++
const ge::gert::KernelArgs *args = updateArgsCtx->GetKernelArgs(ge::kPlacementDevice, 0);
if (args != nullptr) {
  // 使用args->args_data、args->args_size ...
}
```
