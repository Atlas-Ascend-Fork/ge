# GetContextValue

<!-- md-trans-meta sourceCommit=1a04c21b3783a1706494c4794abf0de988978614 translatedAt=2026-12-07T07:23:48.685Z pushedAt=2026-12-16T02:04:46.579Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <exe\_graph/runtime/eager\_op\_execution\_context.h\>
- Library file: liblowering.so

## Function Description

In the [`Execute`](../../ge/EagerExecuteOp/Execute.md) callback, a custom operator can query key information about the current execution context via this API, such as whether it is running on a static graph, whether the address needs refresh, and the root graph id to which it belongs, and adaptively adjust its execution behavior accordingly. Parameters are uniformly interpreted by numeric semantics: Boolean parameters take the value 0 or 1, and numeric parameters take the corresponding numeric value.

## Prototype

```c++
bool GetContextValue(ContextParam key, uint64_t &value) const
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| key | Input | Enumeration key of the interaction parameter. See the following table for its value. |
| value | Output | Queried parameter value. Not written out on query failure. |

**ContextParam value description:**

| Value | Semantics |
| --- | --- |
| kStaticModel | Whether running on static graph (including static subgraphs with dynamic shapes), with a value of 0 or 1. |
| kAddressRefreshEnabled | Whether the output address executed in this round needs refresh, with a value of 0 or 1. |
| kGraphId | Graph id of the root graph to which the current model belongs. Always the root graph value, unaffected by subgraphs. |
| kNodeId | Node id of the current operator node within the graph, unique within the graph. |
| kVectorCoreNum | Number of vector cores available to the current operator node. When the operator attribute is not configured, it falls back in the order of global option > platform default; query fails when all sources are unavailable. |
| kAiCoreNum | Number of AI Cores available to the current operator node. When the operator attribute is not configured, it falls back in the order of global option > platform default; query fails when all sources are unavailable. |
| kAiCpuNum | Number of AICPU cores available to the current operator node (device value). Query fails when not configured or when acquisition fails. |

## Return Value

| Name | Type | Description |
| --- | --- | --- |
| - | bool | Returns true on successful query; returns false when the key is undefined, the parameter is not configured, or the current context is unavailable (value is not written out). |

## Constraints

- The call is valid only within the [`Execute`](../../ge/EagerExecuteOp/Execute.md) callback. The parameter value reflects a snapshot of the context executed in the current round, and the operator should not cache it for use across rounds. A numeric 0 is a valid value (for example, **graph id** is **0**). Use the return value to distinguish "value 0" from "not configured", and do not determine the result only by whether the value is **0**.

## Example

The `Execute` callback is defined in `ge::EagerExecuteOp` (not `BaseCustomOp`) and is called by the framework during online execution:

```c++
class MyOp : public ge::EagerExecuteOp {
  ge::graphStatus Execute(gert::EagerOpExecutionContext *ctx) override {
    // Query the vector core quantity: the return value must be used to distinguish "value 0" from "not configured"; cannot only determine whether value is 0.
    uint64_t vector_core_num = 0U;
    if (!ctx->GetContextValue(gert::ContextParam::kVectorCoreNum, vector_core_num)) {
      // Returns false: the parameter is not configured or the current context is unavailable, in which case value is not written out.
      return ge::GRAPH_FAILED;
    }
    // The query succeeds. vector_core_num is a context snapshot executed in the current round and should not be cached for use across rounds.

    // 0 of a numeric parameter is a valid value: when graph id is 0, true is returned and value is 0. Do not use value==0 to determine failure.
    uint64_t graph_id = 0U;
    if (!ctx->GetContextValue(gert::ContextParam::kGraphId, graph_id)) {
      return ge::GRAPH_FAILED;
    }
    // ...
    return ge::GRAPH_SUCCESS;
  }
};
```
