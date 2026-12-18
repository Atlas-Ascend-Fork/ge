# GetTransactionId (FlowMsg Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:06:49.324Z pushedAt=2026-12-15T10:46:00.963Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the transaction ID in a FlowMsg message. The transaction ID starts from 1 and increments by 1 each time a batch of data is fed, which can be used to identify the batch of data.

## Prototype

```cpp
virtual uint64_t GetTransactionId() const
```

## Parameters

None.

## Return Value

transaction ID.

## Exception Handling

None.

## Constraints

None.
