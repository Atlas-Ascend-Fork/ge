# ResetFlowFuncState (MetaFlowFunc Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:17:19.063Z pushedAt=2026-12-15T10:46:00.990Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

In fault recovery scenarios, quickly reset FlowFunc to the initialized state.

## Prototype

```cpp
int32_t ResetFlowFuncState()
```

## Parameters

None

## Return Value

- 0: SUCCESS.
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

None.

## Constraints

This API is a virtual function. If the user's FlowFunc does not implement the ResetFlowFuncState function, the framework returns FLOW\_FUNC\_ERR\_NOT\_SUPPORT by default (considering that the current FlowFunc does not support this operation), deletes the originally created FlowFunc, creates a new FlowFunc, and then calls the [Init](init-metaflowfunc-class.md) API for initialization.
