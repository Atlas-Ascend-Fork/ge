# IsLogEnable

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:11:37.427Z pushedAt=2026-12-15T10:46:00.976Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Queries whether logs of the corresponding level and type are enabled.

## Prototype

```cpp
virtual bool IsLogEnable(FlowFuncLogLevel level) = 0
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| level | Input | The log level is of the FlowFuncLogLevel type.<br>enum class FLOW_FUNC_VISIBILITY FlowFuncLogLevel {<br>DEBUG = 0,<br>INFO = 1,<br>WARN = 2,<br>ERROR = 3<br>}; |

## Return Value

Whether the log level can be recorded.

## Exception Handling

None.

## Constraints

None.
