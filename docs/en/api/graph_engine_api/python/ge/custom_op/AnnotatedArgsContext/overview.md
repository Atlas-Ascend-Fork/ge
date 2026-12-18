# Overview

<!-- md-trans-meta sourceCommit=dd628786865b80b296c94af810f96925f4bf3fdc translatedAt=2026-12-07T07:27:54.442Z pushedAt=2026-12-16T02:04:46.587Z nl=2 -->

`AnnotatedArgsContext` is the declarative argument context of the current `declare_launch_args` callback, returned by [get_declare_launch_args_ctx](../get_declare_launch_args_ctx.md). Users cannot directly construct this object.

This object is provided by the native layer and is a borrowed view that is valid only within the current `declare_launch_args` callback. After the callback returns or throws an exception, this object becomes invalid; the `WorkspaceAddr` it applies for and the `AnnotatedKernelArgs` it creates also become invalid, and accessing them again throws a `RuntimeError`.

In addition to the main logic stream, a logical auxiliary stream can be requested by key through [request_attached_stream](request_attached_stream.md), and the returned stream ID can be used in `AnnotatedKernelLaunchInfo` to submit a launch on the auxiliary stream. [add_launch](add_launch.md) supports declaring previously submitted predecessor launches through `predecessors`. For cross-stream dependencies, GE automatically generates event synchronization tasks; for same-stream dependencies, no event task is generated.
