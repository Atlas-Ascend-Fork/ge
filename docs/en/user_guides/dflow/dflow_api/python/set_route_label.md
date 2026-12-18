# set\_route\_label

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:56:17.388Z pushedAt=2026-12-15T10:46:01.102Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the route label.

For example, the udf1 and udf2 nodes are deployed on device1 and device2 respectively, and each has two outputs (out0 and out1). If you want each pair of out0 and out1 to be sent to the same device, set the same route\_label for the two output flowmsgs.

## Prototype

```python
set_route_label(self, route_label) -> None
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| route_label | Input | Label of the route. The value 0 indicates that it is not used. |

## Return Value

None

## Exception Handling

None

## Constraints

None
