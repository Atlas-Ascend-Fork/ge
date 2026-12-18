# feed\_data

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:36:33.060Z pushedAt=2026-12-15T10:46:01.046Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Feeds data into a Graph.

## Prototype

```python
feed_data(feed_dict, flow_info=None, timeout=-1, partial_inputs = False) -> int
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| feed_dict | Dict[FlowData, Union["numpy.ndarray", Tensor, List]] | The key is a FlowData node, and the value is any input that can be converted to numpy.ndarray, or dataflow.tensor.<br>When feed_dict is empty, the flow_flags of flow_info must contain DATA_FLOW_FLAG_EOS, in which case partial_inputs does not take effect. |
| flow_info | FlowInfo | Set FlowInfo as required. For details, see [dataflow.FlowInfo](dataflow-FlowInfo.md). |
| timeout | int | Data input timeout, in ms. The value range is [0, 2147483647). A value of -1 indicates that it never times out. |
| partial_inputs | bool | Whether feed_dict supports partial inputs of the model in each call to the feed_data API. The values are as follows.<br><br>  - True: feed_dict can contain only partial inputs of the model.<br>  - False: feed_dict must contain all inputs of the model.<br><br>The default value is False. |

## Return Value

Returns 0 in normal scenarios.

Returns a specific error code and prints an error log in abnormal scenarios.

## Examples

```python
import dataflow as df
graph = df.FlowGraph(...)
graph.feed_data(...)
```

## Constraints

None
