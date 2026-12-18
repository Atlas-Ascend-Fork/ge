# SetTransactionId (FlowMsg Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:27:21.253Z pushedAt=2026-12-15T10:46:01.020Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the transaction ID in a FlowMsg message. The transaction ID starts from 1 and is used to identify a batch of data. When it is set to 0, the custom transaction\_id is not used, and a transaction\_id is automatically generated in an auto-increment manner.

## Prototype

```cpp
virtual void SetTransactionId(uint64_t transactionId)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| transactionId | Input | Transaction ID of the message |

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
