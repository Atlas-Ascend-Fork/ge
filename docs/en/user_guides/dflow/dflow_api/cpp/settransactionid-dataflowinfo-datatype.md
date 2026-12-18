# SetTransactionId (DataFlowInfo Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:27:01.263Z pushedAt=2026-12-15T10:46:01.020Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the transaction ID used for DataFlow data transmission.

## Prototype

```cpp
void SetTransactionId(uint64_t transaction_id)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| transaction_id | Input | Transaction ID used for data transfer.<br>When set to 0, it indicates that no custom transaction_id is used, and a transaction_id is automatically generated internally in an incrementing manner.<br>In data alignment scenarios, the transaction_id is used for routing and alignment. |

## Return Value

None.

## Exception Handling

None.

## Constraints

- It takes effect only when the graph construction API sets SetContainsNMappingNode to true.
- transaction\_id can only increase, not decrease. If it is not set externally, transaction\_id auto-increments starting from 1.
- An error is reported after transaction\_id reaches the uint64\_max value.
- When data alignment is enabled, ensure that the transaction\_id of each batch of input data is consistent; otherwise, data may be misaligned.
- Custom transaction\_id is enabled only when a non-zero value is passed to the SetTransactionId API.
