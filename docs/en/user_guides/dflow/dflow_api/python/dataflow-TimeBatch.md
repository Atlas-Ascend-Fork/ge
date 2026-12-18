# dataflow.TimeBatch

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:34:30.689Z pushedAt=2026-12-15T10:46:01.042Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

The TimeBatch feature is based on UDF.

A normal model processes one data item at a time. When a batch of data needs to be processed at once, this batch of data must be grouped into a batch. The most basic batching method is to directly concatenate the N data items and then add N to the front of the shape. In some scenarios, a certain segment or several segments of time data need to be grouped into a batch and concatenated along a specific dimension. In this case, the TimeBatch feature can be used to group the batch.

In the ASR\(Automatic Speech Recognition\) automatic speech recognition (ASR) scenario, there are two requirements: grouping batches by fixed-length time windows, or grouping an entire batch by time segments (discontinuous time). Both can be implemented through TimeBatch.

## Prototype

```python
TimeBatch(time_window=0, batch_dim=0, drop_remainder=False)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| time_window | int64_t | Integer (unit: ms). When the value is greater than 0, batches are grouped by this time window. When the value is -1, batches are grouped by time segments. Other values cause an error. |
| batch_dim | int64_t | This parameter takes effect only when time_window is set. Value range: [-1, shape dimension].<br><br>  - The default value -1 indicates that a batch dimension is added to dimension 0 of the output shape.<br>  - When shape dimension > batch_dim >= 0, batches are grouped along a specific dimension.<br>  - When batch_dim > shape dimension or batch_dim < -1, an error is reported. |
| drop_remainder | Bool | This parameter takes effect only when time_window is set.<br>It takes effect only when time_window > 0. It specifies whether to discard data when the data duration is less than time_window. The default value is false, which means not to discard. true means to discard. Example:<br>If time_window = 5 ms and the input data duration is 3 ms:<br><br>  - When drop_remainder is not configured or is set to false, the input data is not discarded.<br>  - When drop_remainder is set to true, if the input data does not carry EOS or SEG, the system keeps waiting and does not discard the data. If the input data carries only SEG, the data is discarded. If the input data carries the EOS flag, the input data is discarded and only the EOS flag is passed.<br>  - If the input data does not carry EOS or SEG, the system keeps waiting and does not discard the data.<br>  - If the input data carries only SEG, the data is discarded.<br>  - If the input data carries the EOS flag, the input data is discarded and only the EOS flag is passed. |

## Return Value

None is returned in normal scenarios.

Returns "TypeError" if the parameter type is incorrect.

## Examples

```python
import dataflow as df
# Set each attribute value in time_batch as needed.
time_batch = df.TimeBatch()
time_batch.time_window = 5
time_batch.batch_dim = 0
# Use through the map_input API of FlowNode.
df.FlowNode(...).map_input(..., [time_batch])
```

## Constraints

The current Batch feature cannot perform load sharing. Therefore, in a 2P environment, add \{"ge.exec.logicalDeviceClusterDeployMode", "SINGLE"\}, \{"ge.exec.logicalDeviceId", "\[0:0\]"\} during GE initialization. logicalDeviceId can be \[0:0\] or \[0:1\]. logicalDeviceId is explained as follows.

When logical\_device\_cluster\_deploy\_mode is SINGLE, it specifies that the model is deployed on a specific device.

Configuration format: \[node\_id:device\_id\]

- node\_id: Logical ID of the Ascend AI processor, starting from 0, indicating the device index in the resource configuration file.
- device\_id: Physical ID of the Ascend AI processor.
