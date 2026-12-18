# SetAffinityPolicy

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:19:35.895Z pushedAt=2026-12-15T10:46:00.997Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the balanced distribution affinity.

## Prototype

```cpp
void SetAffinityPolicy(AffinityPolicy affinityPolicy) = 0
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| affinityPolicy | Input | Affinity.<br>enum class AffinityPolicy : int32_t {<br>NO_AFFINITY = 0,  // No affinity required<br>ROW_AFFINITY = 1,  // Row affinity<br>COL_AFFINITY = 2,  // Column affinity<br>}; |

## Return Value

None.

## Exception Handling

None.

## Constraints

None.
