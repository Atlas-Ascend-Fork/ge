# GetOption

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T07:24:23.502Z pushedAt=2026-12-16T02:04:46.580Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <exe\_graph/runtime/eager\_op\_execution\_context.h\>
- Library file: liblowering.so

## Function Description

Options are queried with three-level merge semantics across the global, session, and graph scopes (the graph scope has the highest priority), allowing a custom operator to read configuration items that affect its own behavior (such as `ge.exec.atomicCleanPolicy` and `ge.hardwareInfo`) in the [`Execute`](../../ge/EagerExecuteOp/Execute.md) callback without needing to know the source scope of the option.

## Prototype

```c++
ge::graphStatus GetOption(const ge::AscendString &option_key, ge::AscendString &option_value) const
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| option_key | Input | Option key, such as `ge.exec.atomicCleanPolicy`. |
| option_value | Output | The queried option value. It is not written out when the query fails. |

## Return Value

| Name | Type | Description |
| --- | --- | --- |
| - | ge::graphStatus | Returns `GRAPH_SUCCESS` on a successful query; returns a failure status code when the option is not configured or the current context is unavailable (the value is not written out). |

## Constraints

- This API is valid only when called within the [`Execute`](../../ge/EagerExecuteOp/Execute.md) callback. It reads the options visible in the current execution context. Operators should not rely on cross-round consistency. Option values carry string semantics, and their numeric meanings are defined by the options themselves, so operators must parse them on their own.
- The V2 executor passes through only the following options to custom operators:
  - `ge.exec.staticMemoryPolicy`
  - `ge.exec.atomicCleanPolicy`
  - `ge.hardwareInfo`
- Querying on an asynchronous execution thread returns failure for other keys.

## Example

The `Execute` callback is defined in `ge::EagerExecuteOp` (not `BaseCustomOp`) and is called by the framework during online execution:

```c++
class MyOp : public ge::EagerExecuteOp {
  ge::graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    // Read configuration items that affect its own behavior: no need to be aware of whether the option comes from the global, session, or graph level (the three levels are already merged).
    ge::AscendString atomic_clean_policy;
    const ge::graphStatus ret = ctx->GetOption("ge.exec.atomicCleanPolicy", atomic_clean_policy);
    if (ret != ge::GRAPH_SUCCESS) {
      // The option is not configured or the current context is unavailable: in this case, option_value is not written out and must not be used.
      return ge::GRAPH_FAILED;
    }
    // The value is a string semantics. The meaning of the value is defined by the option itself, and the operator needs to parse it itself.
    // For example, atomic_clean_policy may be a string such as "1" or "2".

    // Querying a non-pass-through key on an asynchronous execution thread returns failure, and the operator needs to handle it along the failure path.
    ge::AscendString other_option;
    if (ctx->GetOption("ge.someOtherOption", other_option) != ge::GRAPH_SUCCESS) {
      // Use the default behavior.
    }
    // ...
    return ge::GRAPH_SUCCESS;
  }
};
```
