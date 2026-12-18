# get\_transaction\_id

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:47:15.222Z pushedAt=2026-12-15T10:46:01.078Z nl=2 -->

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

```python
get_transaction_id(self) -> int
```

## Parameters

None

## Return Value

transaction ID.

## Exception Handling

None

## Constraints

None
