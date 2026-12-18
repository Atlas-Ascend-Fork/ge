# Overview

<!-- md-trans-meta sourceCommit=dd628786865b80b296c94af810f96925f4bf3fdc translatedAt=2026-12-07T07:29:47.663Z pushedAt=2026-12-16T02:04:46.590Z nl=2 -->

`EagerOpExecutionContext` is the runtime execution context used by the [execute](../execute.md) function in Python custom operator implementations. Users obtain this object through [get_execute_ctx](../get_execute_ctx.md) and cannot construct it directly.

The object is a borrowed view that is valid only within the current `execute`. Through the object, you can query the output `Tensor`, request output and workspace memory, obtain the execution stream handle, and request a framework-managed auxiliary stream by key. After `execute` completes, the context and the borrowed objects it returns become invalid.
