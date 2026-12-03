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

**场景一：获取args指针**

```c++
const gert::KernelArgs *args = ctx->GetKernelArgs(ge::kPlacementDevice, 0);
if (args != nullptr) {
  // 使用args->args_data、args->args_size ...
}
```

**场景二：I/O地址变化时刷新host侧args中的地址字段**

`UpdateHostArgs` 由框架在I/O地址变化时回调，定义于`ge::ArgsUpdater`（非`BaseCustomOp`）。算子需先在`DeclareLaunchArgs`阶段通过`MallocReadOnlyDevArgs`申请args，本接口按申请顺序取回（首次申请对应index 0）。

```c++
struct AddArgs {  // 与DeclareLaunchArgs阶段申请的args布局一致
  void *x_ptr;
  void *y_ptr;
  void *z_ptr;
};

class MyOp : public ge::ArgsUpdater {
  ge::graphStatus UpdateHostArgs(gert::UpdateArgsContext *ctx) override {
    // 获取输入输出张量的最新地址
    const gert::Tensor *input_x = ctx->GetInputTensor(0);
    const gert::Tensor *input_y = ctx->GetInputTensor(1);
    const gert::Tensor *output_z = ctx->GetOutputTensor(0);
    if (input_x == nullptr || input_y == nullptr || output_z == nullptr) {
      return ge::GRAPH_FAILED;
    }
    // 获取host侧args指针
    const gert::KernelArgs *host_args = ctx->GetKernelArgs(ge::kPlacementHost, 0);
    if (host_args == nullptr) {
      return ge::GRAPH_FAILED;
    }
    // 仅刷新args中的地址字段
    auto *args = static_cast<AddArgs *>(host_args->args_data);
    args->x_ptr = const_cast<void *>(input_x->GetAddr());
    args->y_ptr = const_cast<void *>(input_y->GetAddr());
    args->z_ptr = const_cast<void *>(output_z->GetAddr());
    return ge::GRAPH_SUCCESS;
  }
};
```
