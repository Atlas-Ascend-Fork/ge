# MetaMultiFunc Registration Function Macro

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:14:24.757Z pushedAt=2026-12-15T10:46:00.981Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Registers the implementation class of MetaMultiFunc.

## Prototype

```cpp
FLOW_FUNC_REGISTRAR(clazz)
```

> [!NOTE]
>The following is an example of using this function:
>FLOW\_FUNC\_REGISTRAR\(UserFlowFunc\).RegProcFunc\("xxx\_func", &UserFlowFunc::Proc1\).RegProcFunc\("xxx\_func", &UserFlowFunc::Proc2\);

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| clazz | Input | Class name of the MetaMultiFunc class implementation. |

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
