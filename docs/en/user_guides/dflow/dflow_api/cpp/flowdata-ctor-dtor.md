# FlowData Constructor and Destructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T06:52:51.664Z pushedAt=2026-12-15T10:46:00.922Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

FlowData constructor and destructor. The constructor returns a FlowData node.

## Prototype

```cpp
FlowData(const char *name, int64_t index)
~FlowData() override
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| name | Input | Name of the input node, which must be unique across the entire graph. |
| index | Input | Index of the input node. The input indexes in the entire graph must be accumulated starting from 0, indicating the order of inputs in the graph. |

## Return Value

Returns a FlowData node.

## Exception Handling

None.

## Constraints

None.
