# dataflow.FlowFlag

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:32:26.770Z pushedAt=2026-12-15T10:46:01.035Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Sets the flags in the FlowMsg message header.

## Prototype

Not involved

## Parameters

The enumeration values are as follows:

- FlowFlag.DATA\_FLOW\_FLAG\_EOS
- FlowFlag.DATA\_FLOW\_FLAG\_SEG

## Return Value

None

## Examples

```python
import dataflow as df
flow_info = df.FlowInfo()
flow_info.flow_flags = df.FlowFlag.DATA_FLOW_FLAG_EOS
```

## Constraints

None
