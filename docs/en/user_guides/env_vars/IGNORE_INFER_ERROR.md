# IGNORE\_INFER\_ERROR

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T08:00:46.724Z pushedAt=2026-12-15T10:46:01.113Z nl=2 -->

## Feature Description

**This environment variable is an experimental feature and may change in later versions.**

Switch for skipping the operator prototype deliverable validation when integrating operators into a graph. Deliverables include the implementation of operator graph integration adaptation functions such as shape inference.

- Non-empty: When the deliverable for integrating operators into a graph is missing, the validation error is skipped during operator compilation, allowing the use case to recover quickly.
- Not configured: (Default) When the deliverable for integrating operators into a graph is missing, operator compilation reports an error.

## Configuration Example

The value "1" in the following example is only a reference sample. You can set it to any other non-empty string.

```bash
export IGNORE_INFER_ERROR=1
```

## Constraints

This environment variable is not recommended. It is intended only for scenarios where the deliverables for integrating user-defined operators into a graph are missing and a compilation error occurs, and you want to quickly restore the use case.

If the deliverables for integrating custom operators into a graph are missing (for example, the InferDataType implementation is missing), a build failure or precision issue may occur. It is recommended that you see the "Programming Guide \> Appendix \> Integrating Operators into a Graph (GE Graph) Development" section in the [Ascend C Operator Development Guide](https://gitcode.com/cann/asc-devkit/blob/9.3.0/docs/en/guide/index.md) manual to complete the missing parts.

## Applicable Products

<!-- npu="950,A3,910b,910,310p,310b" id1 -->
All chips supported
<!-- end id1 -->

<!-- @ref: ge/res/docs/zh/user_guides/env_vars/IGNORE_INFER_ERROR_res.md#id1 -->
