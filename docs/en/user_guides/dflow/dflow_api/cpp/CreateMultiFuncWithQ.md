# CreateMultiFuncWithQ

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:48:17.279Z pushedAt=2026-12-15T10:46:00.909Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Creates a multi-func processing object and processing function whose input type is [FlowMsgQueue](flowmsgqueue-class.md). This API is used internally by the framework and is not directly used by users.

## Prototype

Creates a flow func processing object and processing function with streaming input (that is, the function input is a queue), specifically when the flow func input is flowMsgQueue.

```cpp
int32_t CreateMultiFuncWithQ(std::shared_ptr<MetaMultiFunc> &multiFunc,
std::map<AscendString, PROC_FUNC_WITH_CONTEXT_Q> &procFuncWithQMap) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| multiFunc | Output | Multi-func instance object |
| procFuncWithQMap | Output | Processing function of the multi-flow func whose input type is FlowMsgQueue. |

## Return Value

- FLOW\_FUNC\_SUCCESS: success
- Other values indicate failure.

## Exception Handling

None.

## Constraints

None.
