# set\_transaction\_id

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:56:44.536Z pushedAt=2026-12-15T10:46:01.103Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the transaction ID used for DataFlow data transfer.

## Prototype

```python
set_transaction_id(self, transaction_id) -> None
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| transaction_id | Input | Transaction ID used for data transfer.<br>When set to 0, it indicates that no custom transaction_id is used, and a transaction_id is automatically generated internally in an incrementing manner.<br>In data alignment scenarios, the transaction_id is used for routing and alignment. |

## Return Value

None

## Exception Handling

None

## Constraints

None
