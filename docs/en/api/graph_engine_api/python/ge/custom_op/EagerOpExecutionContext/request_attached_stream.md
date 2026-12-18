# request\_attached\_stream

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:30:44.302Z pushedAt=2026-12-16T02:04:46.593Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Applies for a framework-managed physical auxiliary stream by key, so that an Eager Python custom operator can deliver the kernel to the auxiliary stream for execution in the [execute](../execute.md) callback, running concurrently with the execution stream.

- On the first application, the framework creates a physical stream. Subsequent applications with the same key within the same model execution instance directly return the created stream handle, supporting reuse across nodes and operator types.
- Different keys return different stream handles. Auxiliary streams of different model execution instances are isolated from each other and are not shared even if the keys are the same.

## Prototype

```python
request_attached_stream(key: str, flags: int = 0) -> Optional[int]
```

## Parameters

| Parameter | Input/Output | Description |
| :--- | :--- | :--- |
| key | Input | Auxiliary stream reuse key, of type `str`, which cannot be an empty string. |
| flags | Input | Stream creation flag, of type `int`, defaulting to `0`. Pass the integer value corresponding to the `RT_STREAM_*` macro. Multiple flags can be combined with bitwise OR. The values are subject to `rt_external_stream.h` of the installed CANN version. See [the flag definitions in the Runtime source code](https://gitcode.com/cann/runtime/blob/9.3.0/pkg_inc/runtime/rt_external_stream.h#L22-L43). This parameter takes effect only when the auxiliary stream is created for the first time and is ignored when an existing auxiliary stream is reused. |

## Return Value

| Type | Description |
| :--- | :--- |
| int | On success, returns the integer representation of the framework-managed auxiliary stream handle, which can be directly used as the stream input of APIs such as `acl.rt.launch_kernel_with_config`. |
| None | Returns `None` when the current execution path does not support auxiliary stream application, or when auxiliary stream creation or model binding fails. The caller can fall back to the execution stream returned by [get_stream](get_stream.md). |

## Constraints

- This API can be called only within the current `execute` call stack. A `ValueError` is raised when `key` is an empty string, and a `RuntimeError` is raised when a valid `key` is used after the context becomes invalid.
- The operator must use an event to merge auxiliary stream tasks into the execution stream returned by [get_stream](get_stream.md), ensuring that the framework reclaims or reuses the parameter and output memory only after the auxiliary stream kernel execution completes. In the model recording scenario, use `acl.rt.create_event_with_flag` to create the event. See the example below for the flag combination. After each call to `acl.rt.stream_wait_event`, call `acl.rt.reset_event` on the same stream to clear the trigger state of the current round.
- The auxiliary stream is managed by the framework. The operator uses the returned stream handle only in the current callback and must not call `acl.rt.destroy_stream` to destroy the handle.
- The pyACL Event is managed by the operator. Tasks recorded by static model recording reference the Event during replay. The Event must be destroyed only after all tasks that reference it complete and the model no longer needs to be replayed. If the same operator implementation serves multiple model execution instances, manage the Event separately for each execution instance to avoid sharing the pair of Events in the example.
- This API does not support concurrent calls.
- `CANN-FMK-` is the auxiliary stream key prefix used internally by the framework (for example, HCCL). User-defined custom operators should avoid naming keys with this prefix.

## Example

The following example uses pyACL APIs to load the kernel binary, assemble parameters, and deliver the kernel to the auxiliary stream. The example applies to a single operator node in a single model execution instance, where executions of each round do not overlap.

```python
import acl
import ctypes

from ge.custom_op import get_execute_ctx, register_op_impl

_AUX_KEY = "my_aux"
_BLOCK_SIZE = 1024


def _check_acl(ret, action):
    if ret != 0:
        raise RuntimeError("{} failed, ret={}".format(action, ret))


# Values are from acl_rt.h, which are ACL_EVENT_SYNC, ACL_EVENT_CAPTURE_STREAM_PROGRESS, and ACL_EVENT_TIME_LINE in order.
_EVENT_FLAGS = 0x1 | 0x2 | 0x8


@register_op_impl(op_type="MyAttachedStreamOp")
class MyAttachedStreamOp:
    def __init__(self):
        # Keep the Event used in this example for reuse when the model is replayed.
        self._ev_in = None
        self._ev_out = None

    def _ensure_events(self):
        if self._ev_in is not None:
            return
        # Return an (event, ret) tuple, which must be unpacked.
        ev_in, ret = acl.rt.create_event_with_flag(_EVENT_FLAGS)
        _check_acl(ret, "acl.rt.create_event_with_flag(ev_in)")
        ev_out, ret = acl.rt.create_event_with_flag(_EVENT_FLAGS)
        _check_acl(ret, "acl.rt.create_event_with_flag(ev_out)")
        self._ev_in, self._ev_out = ev_in, ev_out

    def execute(self, x, y) -> None:
        ctx = get_execute_ctx()
        z = ctx.malloc_output_tensor(0, x.shape, x.format, x.data_type)

        main_stream = ctx.get_stream()
        aux_stream = ctx.request_attached_stream(_AUX_KEY)
        if aux_stream is None:
            raise RuntimeError("failed to request attached stream")

        self._ensure_events()
        ev_in, ev_out = self._ev_in, self._ev_out

        # 1. Record the Event on the execution stream, and wait and reset it on the auxiliary stream to ensure that the auxiliary stream kernel reads the ready input.
        _check_acl(acl.rt.record_event(ev_in, main_stream), "acl.rt.record_event")
        _check_acl(acl.rt.stream_wait_event(aux_stream, ev_in), "acl.rt.stream_wait_event")
        _check_acl(acl.rt.reset_event(ev_in, aux_stream), "acl.rt.reset_event")

        # 2. Assemble the parameters and deliver the kernel to the auxiliary stream.
        func_handle = self._load_kernel()
        args_handle, ret = acl.rt.kernel_args_init(func_handle)
        _check_acl(ret, "acl.rt.kernel_args_init")
        # The ctypes object must remain valid until launch returns. Otherwise, the host memory pointed to by the parameter is reclaimed.
        keep_alive = []
        for addr in (x.addr, y.addr, z.addr):
            holder = ctypes.c_uint64(int(addr))
            keep_alive.append(holder)
            _check_acl(
                acl.rt.kernel_args_append(args_handle, ctypes.addressof(holder), ctypes.sizeof(holder)),
                "acl.rt.kernel_args_append",
            )
        _check_acl(acl.rt.kernel_args_finalize(args_handle), "acl.rt.kernel_args_finalize")
        blocks = int(x.shape_size) // _BLOCK_SIZE
        _check_acl(
            acl.rt.launch_kernel_with_config(func_handle, blocks, aux_stream, [], args_handle, 0),
            "acl.rt.launch_kernel_with_config",
        )

        # 3. Record the Event on the auxiliary stream, and wait and reset it on the execution stream to merge the auxiliary stream tasks into the execution stream.
        _check_acl(acl.rt.record_event(ev_out, aux_stream), "acl.rt.record_event")
        _check_acl(acl.rt.stream_wait_event(main_stream, ev_out), "acl.rt.stream_wait_event")
        _check_acl(acl.rt.reset_event(ev_out, main_stream), "acl.rt.reset_event")
        # Destroy the Event only after the tasks that reference these Events complete and the model no longer needs to be replayed.
```
