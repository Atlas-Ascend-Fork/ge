# declare\_launch\_args

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:27:42.290Z pushedAt=2026-12-16T02:04:46.586Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Declarative kernel launch parameter callback for Python custom operators. After the implementation class is registered through [register_op_impl](register_op_impl.md) and provides a callable `declare_launch_args` method, GE assembles the input, output, and attribute parameters according to the Ascend IR operator prototype and calls this method during the compilation phase. The callback creates `AnnotatedKernelArgs` and allocates workspace through [get_declare_launch_args_ctx](get_declare_launch_args_ctx.md), and submits `AnnotatedKernelLaunchInfo`.

## Prototype

```python
def declare_launch_args(self, input_0, ..., output_0, ..., *, attr_0, ...) -> None
```

The parameter names above only indicate parameter positions. The actual number of parameters and attribute names are determined by the **Ascend IR** operator prototype of the operator.

## Parameters

GE binds parameters according to the Ascend IR operator prototype in the following order:

| Parameter | Binding Rule |
| :--- | :--- |
| Input parameters | Placed at the beginning of the parameter list. A required input is passed as `Tensor`, an optional input as `Optional[Tensor]`, and a dynamic input as `List[Tensor]`. |
| Output parameters | Placed after all input parameters. A required output is passed as `Tensor`, and a dynamic output as `List[Tensor]`. |
| Attribute parameters | Placed after all input and output parameters, and must use keyword-only parameters. The parameter names, order, and types are consistent with the Ascend IR operator prototype. |

The parameter types are determined by the Ascend IR operator prototype. When a parameter provides a type annotation, the annotation must be consistent with the corresponding input, output, or attribute type.

## Constraints

- `declare_launch_args` can only be used in schema-bound form. The operator must have an Ascend IR operator prototype; otherwise, a `RuntimeError` is thrown during validation or invocation.
- The callback must not declare variadic positional parameters or variadic keyword parameters. A `TypeError` is thrown when the number, order, or attribute names of inputs, outputs, and attributes do not match.
- The callback must return `None` and must declare the `-> None` return annotation.
- `get_declare_launch_args_ctx()` can only be called within the current synchronous `declare_launch_args` callback. The returned `AnnotatedArgsContext`, `AnnotatedKernelArgs`, `WorkspaceAddr`, and their derived borrowed objects can only be used within the current callback and become invalid after the callback returns or throws an exception.
- The `instance_index` of `AnnotatedKernelArgs.append_input` and `append_output` uses the instance-flattened index of the inputs and outputs of the current compute node; instances expanded from dynamic inputs or outputs use consecutive indices.
- After calling `AnnotatedArgsContext.add_launch`, the passed `AnnotatedKernelArgs` is consumed and cannot be used again.
- When an auxiliary stream is required, allocate a logical auxiliary stream ID by key through [AnnotatedArgsContext.request_attached_stream](AnnotatedArgsContext/request_attached_stream.md), and use it as the `stream_id` of `AnnotatedKernelLaunchInfo`; declare the predecessor dependencies through the `predecessors` of [add_launch](AnnotatedArgsContext/add_launch.md).
- At least one launch must be located on the main stream (the return value of `get_stream_id()`). Declare the dependency paths of inter-stream tasks through `predecessors` to ensure that auxiliary stream tasks converge to the main stream before the operator ends. GE generates event tasks according to the declared cross-stream dependencies and does not automatically fill in missing convergence dependencies.

## Examples

```python
from ge.custom_op import (
    AnnotatedKernelLaunchInfo,
    get_declare_launch_args_ctx,
    register_op_impl,
)
from ge.runtime import Tensor


kernel_bin = b"..."


@register_op_impl(op_type="AnnotatedAddCustom")
class AnnotatedAddCustom:
    def declare_launch_args(self, x1: Tensor, x2: Tensor, y: Tensor) -> None:
        ctx = get_declare_launch_args_ctx()
        args = ctx.create_kernel_args()
        args.append_input(0, x1)
        args.append_input(1, x2)
        args.append_output(0, y)
        ctx.add_launch(
            AnnotatedKernelLaunchInfo(
                kernel_name="add_custom",
                kernel_bin=kernel_bin,
                block_dim=8,
                stream_id=ctx.get_stream_id(),
            ),
            args,
        )
```
