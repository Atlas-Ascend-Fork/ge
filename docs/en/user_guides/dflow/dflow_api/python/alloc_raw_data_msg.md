# alloc\_raw\_data\_msg

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:30:44.437Z pushedAt=2026-12-15T10:46:01.030Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Allocates a contiguous memory block based on the input size to carry FlowMsg of the raw data type.

## Prototype

```python
alloc_raw_data_msg(self, size, align:Optional[int] = 64) -> FlowMsg
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| size | Input | Size of the memory to be allocated, in bytes. |
| align | Input | Alignment size of the applied memory address. Value range: [32, 64, 128, 256, 512, 1024]. The default value is 64. |

## Return Value

Returns a FlowMsg instance on success. Returns None if the allocation fails.

## Exception Handling

None

## Constraints

None
