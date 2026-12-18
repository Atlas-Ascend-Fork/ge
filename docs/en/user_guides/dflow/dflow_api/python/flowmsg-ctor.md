# FlowMsg Constructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:38:33.712Z pushedAt=2026-12-15T10:46:01.052Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Constructor of FlowMsg.

## Prototype

```python
__init__(self, flow_msg: flowfunc_wrapper.FlowMsg) -> None
```

## Parameters

FlowMsg defined in the flowfunc\_wrapper module. During actual execution, it is passed in by the C++ code and mapped to the flowfunc\_wrapper FlowMsg object through the pybind11 binding.

## Return Value

Returns an object of the FlowMsg type.

## Exception Handling

None

## Constraints

None
