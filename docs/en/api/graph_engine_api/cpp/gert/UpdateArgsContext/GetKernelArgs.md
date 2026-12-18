# GetKernelArgs

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T07:26:43.267Z pushedAt=2026-12-16T02:04:46.586Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: **\#include <exe\_graph/runtime/update\_args\_context.h\>**
- Library file: **liblowering.so**

## Function Description

Obtains the kernel args (parameter data pointer, size, and memory location information) at a specified memory location and index, for use by custom operators in args memory management and address refresh scenarios. It is used together with [`MallocReadOnlyDevArgs`](../EagerOpExecutionContext/MallocReadOnlyDevArgs.md): first allocate args through that API, and then obtain them through this API in allocation order.

## Prototype

const KernelArgs \*GetKernelArgs(Placement placement, size\_t index) const

## Parameters

| Parameter | Input/Output | Description |
| :----------- | :------: | :----------- |
| placement | Input | Memory location. `kPlacementHost`: obtain host args; `kPlacementDevice`: obtain device args. |
| index | Input | args index, in the range [0, N), where N is the number of args allocated through `MallocReadOnlyDevArgs`; it corresponds to the allocation order (the first allocation corresponds to index 0, and subsequent ones increase in sequence). |

## Return Value

Read-only [KernelArgs](../KernelArgs.md) pointer; returns **nullptr** on failure.

## Constraints

- The return value is a read-only pointer. Operators must not modify args data through it.

## Example

**Scenario 1: Obtain the args pointer**

```c++
const gert::KernelArgs *args = ctx->GetKernelArgs(ge::kPlacementDevice, 0);
if (args != nullptr) {
  // Use args->args_data, args->args_size ...
}
```

**Scenario 2: Refresh the address field in host-side args when the I/O address changes**

`UpdateHostArgs` is called back by the framework when the I/O address changes. It is defined in `ge::ArgsUpdater` (not `BaseCustomOp`). The operator must first allocate args through `MallocReadOnlyDevArgs` in the `DeclareLaunchArgs` phase. This API retrieves them in allocation order (the first allocation corresponds to index 0).

```c++
struct AddArgs {  // Same layout as the args allocated in the DeclareLaunchArgs phase
  void *x_ptr;
  void *y_ptr;
  void *z_ptr;
};

class MyOp : public ge::ArgsUpdater {
  ge::graphStatus UpdateHostArgs(gert::UpdateArgsContext *ctx) override {
    // Obtain the latest addresses of the input and output tensors
    const gert::Tensor *input_x = ctx->GetInputTensor(0);
    const gert::Tensor *input_y = ctx->GetInputTensor(1);
    const gert::Tensor *output_z = ctx->GetOutputTensor(0);
    if (input_x == nullptr || input_y == nullptr || output_z == nullptr) {
      return ge::GRAPH_FAILED;
    }
    // Obtain the host-side args pointer
    const gert::KernelArgs *host_args = ctx->GetKernelArgs(ge::kPlacementHost, 0);
    if (host_args == nullptr) {
      return ge::GRAPH_FAILED;
    }
    // Refresh only the address field in args
    auto *args = static_cast<AddArgs *>(host_args->args_data);
    args->x_ptr = const_cast<void *>(input_x->GetAddr());
    args->y_ptr = const_cast<void *>(input_y->GetAddr());
    args->z_ptr = const_cast<void *>(output_z->GetAddr());
    return ge::GRAPH_SUCCESS;
  }
};
```
