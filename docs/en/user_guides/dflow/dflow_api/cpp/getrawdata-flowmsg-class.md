# GetRawData (FlowMsg Class)

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:03:05.176Z pushedAt=2026-12-15T10:46:00.951Z nl=2 -->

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
virtual Status GetRawData(void *&dataPtr, uint64_t &dataSize) const
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| dataPtr | Output | Data pointer of RawData |
| dataSize | Output | Data size of RawData |

## Return Value

- 0: SUCCESS.
- other: FAILED. For details, see the error codes.

## Exception Handling

Data of a non-RawData type FLOW\_FUNC\_FAILED.

## Constraints

None.
