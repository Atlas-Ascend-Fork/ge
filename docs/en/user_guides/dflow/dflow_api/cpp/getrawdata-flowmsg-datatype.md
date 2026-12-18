# GetRawData (FlowMsg Data Type)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:03:18.306Z pushedAt=2026-12-15T10:46:00.951Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Gets the data pointer and data size corresponding to data of the RawData type.

## Prototype

```cpp
virtual Status GetRawData(void *&data_ptr, uint64_t &data_size) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dataPtr | Output | Data pointer of RawData |
| dataSize | Output | Data size of RawData |

## Return Value

- 0: SUCCESS.
- other: FAILED

## Exception Handling

None.

## Constraints

None.
