# CreateMultiFunc

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:47:59.383Z pushedAt=2026-12-15T10:46:00.908Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Creates a multi-func processing object and handler function. This function is used internally by the framework and is not directly used by users.

## Prototype

Creates a common flow func processing object and handler function, that is, when the flow func input is flowMsg.

```cpp
int32_t CreateMultiFunc(std::shared_ptr<MetaMultiFunc> &multiFunc,
std::map<AscendString, PROC_FUNC_WITH_CONTEXT> &procFuncMap) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| multiFunc | Output | Multi-func instance object |
| procFuncMap | Output | Processing function of the multi-flow func. |

## Return Value

- FLOW\_FUNC\_SUCCESS: success
- Other values indicate failure.

## Exception Handling

None.

## Constraints

None.
