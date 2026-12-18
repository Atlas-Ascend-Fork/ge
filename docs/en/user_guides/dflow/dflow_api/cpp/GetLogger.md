# GetLogger

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:01:10.213Z pushedAt=2026-12-15T10:46:00.945Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the log implementation class.

## Prototype

```cpp
static FlowFuncLogger &GetLogger(FlowFuncLogType type)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| type | Input | Log type, which is FlowFuncLogType<br>enum class FLOW_FUNC_VISIBILITY FlowFuncLogType {<br>DEBUG_LOG = 0, // Debug log<br>RUN_LOG = 1  // Run log<br>}; |

## Return Value

Log implementation class.

## Exception Handling

None.

## Constraints

None.
