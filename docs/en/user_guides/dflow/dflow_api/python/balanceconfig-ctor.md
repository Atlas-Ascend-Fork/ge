# BalanceConfig Constructor

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:31:06.947Z pushedAt=2026-12-15T10:46:01.031Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Constructor of BalanceConfig.

## Prototype

```python
__init__(self, row_num: int, col_num: int, affinity_policy: AffinityPolicy = AffinityPolicy.NO_AFFINITY) -> None
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| row_num | Input | Number of rows in the weight matrix |
| col_num | Input | Number of columns in the weight matrix |
| affinity_policy | Input | Affinity policy. The default is non-affinity. |

## Return Value

Returns a BalanceConfig object.

## Exception Handling

None

## Constraints

None
