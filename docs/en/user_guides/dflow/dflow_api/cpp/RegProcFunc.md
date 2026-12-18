# RegProcFunc

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:17:05.496Z pushedAt=2026-12-15T10:46:00.989Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Registers a multi-flow func handler function, and registers the flow func in combination with the [MetaMultiFunc Registration Function Macro](metamultifunc-register-func-macro.md).

## Prototype

- Registers a common flow func, which is used when the flow func input is flowMsg.

    ```cpp
    FlowFuncRegistrar &RegProcFunc(const char *flowFuncName, const CUSTOM_PROC_FUNC &func)
    ```

- Registers a streaming-input flow func (that is, the function input parameter is a queue), which is used when the flow func input is flowMsgQueue.

    ```cpp
    FlowFuncRegistrar &RegProcFunc(const char *flowFuncName, const CUSTOM_PROC_FUNC_WITH_Q &func)
    ```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| flowFuncName | Input | Name of the flow func. It cannot be set to NULL and must end with **\0**. |
| func | Input | Handler function of the multiple flow func. The handler function prototype is<br>`using CUSTOM_PROC_FUNC = std::function<int32_t(<br>T *, const std::shared_ptr<MetaRunContext> &, const std::vector<std::shared_ptr<FlowMsg>> &)>;`<br>or<br>`using CUSTOM_PROC_FUNC_WITH_Q = std::function<int32_t(<br>T*, const std::shared_ptr<MetaRunContext> &, const std::vector<std::shared_ptr<FlowMsgQueue>> &)>;` |

## Return Value

Returns the current FlowFuncRegistrar class object.

## Exception Handling

None.

## Constraints

None.
