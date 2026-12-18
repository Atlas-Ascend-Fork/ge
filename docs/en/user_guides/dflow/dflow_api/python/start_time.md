# start\_time

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:57:16.491Z pushedAt=2026-12-15T10:46:01.105Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Reads and sets the start time of FlowInfo as a property.

## Prototype

```python
@property
def start_time(self)
@start_time.setter
def start_time(self, new_value)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| new_value | int | Value of the start time of FlowInfo to be set. |

## Return Value

start\_time property.

## Examples

```python
import dataflow as df
graph = df.FlowGraph(...)
flowinfo = df.FlowInfo(...)
flowinfo.start_time = 100
print(flowinfo.start_time)
```

## Constraints

None
