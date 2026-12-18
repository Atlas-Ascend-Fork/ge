# append\_custom\_data\_block

<!-- md-trans-meta sourceCommit=1ae14f31c8fb50fd45ed982f82fbb1189669f808 translatedAt=2026-12-07T07:28:56.471Z pushedAt=2026-12-16T02:04:46.590Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Appends a read-only custom data block, such as tiling data or a constant table, to the current kernel parameter sequence. The data is deep-copied on call, so the original byte string does not need to be retained after the call returns.

The data is saved with the model and uploaded to the device when the model is loaded. It occupies one 8-byte pointer slot in the parameter sequence, and the kernel reads the data through this device address. The data length is not automatically passed to the kernel.

## Prototype

```python
append_custom_data_block(data: bytes) -> None
```

## Parameters

| Parameter | Input/Output | Description |
| :--- | :--- | :--- |
| data | Input | Non-empty bytes, which may contain zero bytes. Other data can be converted via `bytes(bytearray_value)` or `array.tobytes()`. The byte layout and endianness must be consistent with the kernel. |

## Return Value

None

## Constraints

- This method can only be called on the object created by `create_kernel_args()` in the current `declare_launch_args` callback. The object cannot be reused after it is passed to `add_launch`.
- It can be interleaved with input, output, workspace, and scalar parameters. The call order determines the parameter order. Appending multiple data blocks is allowed.
- The data is fixed at compile time and read-only at runtime. For writable runtime data, use [append_workspace](append_workspace.md).
- The kernel must determine the length through an agreed fixed layout, a self-describing header, or an additional `append_scalar(len(data))` length slot.
- A single data block and the total data volume of a single launch must not exceed `UINT32_MAX`, and the number of parameter slots must not exceed 8192. Exceeding these limits causes a failure in compile-time task generation, and is not checked at append time.
- A `ValueError` is raised when the data is empty, and a `TypeError` is raised when the type is not `bytes`. A `RuntimeError` is raised when the parameter constructor is invalidated or consumed, or when the underlying append returns a failure.
- The device address of the data block is aligned to 512 bytes. The kernel must ensure that its access does not go out of bounds.
- End-side offline models and OM2 models are not supported. An explicit error is reported at compile time.

## Example

```python
import struct
from ge.custom_op import AnnotatedKernelLaunchInfo, get_declare_launch_args_ctx
from ge.runtime import Tensor


def declare_launch_args(self, x1: Tensor, x2: Tensor, y: Tensor) -> None:
    ctx = get_declare_launch_args_ctx()
    args = ctx.create_kernel_args()
    data = struct.pack("<II", 8, 16)
    args.append_input(0, x1)
    args.append_input(1, x2)
    args.append_output(0, y)
    args.append_custom_data_block(data)
    args.append_scalar(len(data))
    launch_info = AnnotatedKernelLaunchInfo(
        kernel_name="add_custom",
        kernel_bin=b"...",  # Replace with the actual kernel binary byte string.
        block_dim=8,
        stream_id=ctx.get_stream_id(),
    )
    ctx.add_launch(launch_info, args)
```
