# SetExceptionCatch

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:22:15.636Z pushedAt=2026-12-15T10:46:01.005Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets whether the user exception catch function is enabled.

## Prototype

```cpp
FlowGraph &SetExceptionCatch(bool enable_exception_catch)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| enable_exception_catch | Input | Whether to enable the user exception catch function. The value can be:<br><br>  - **true**: enables the exception function.<br>  - **false**:  disables the exception function.<br><br>Default value: **false**. |

## Return Value

Returns the current object.

## Exception Handling

None.

## Constraints

When the exception function is enabled, you must also use the [SetInputsAlignAttrs](SetInputsAlignAttrs.md) API to enable the data alignment function. Otherwise, a compilation error is reported.
