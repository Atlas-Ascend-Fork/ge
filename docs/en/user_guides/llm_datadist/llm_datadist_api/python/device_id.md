# device\_id

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:33:21.348Z pushedAt=2026-12-15T10:46:01.166Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 inference products: Supported
<!-- end id2 -->
<!-- npu="910b" id3 -->
- Atlas A2 training products: Not supported
<!-- end id3 -->

## Function Description

Sets the device ID of the current process, corresponding to the underlying ge.exec.deviceId configuration item.

## Prototype

```python
device_id(device_id)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| device_id | Union[int, List[int], Tuple[int]] | Sets the device ID of the current process. It can be configured as a single value or a list. When configured as a list, separate the values with half-width commas.<br><br>  - In a single-process single-device scenario, configure a single value, for example: 0<br>  - In a single-process multi-device scenario, configure a list, for example: [0, 1] |

## Examples

```python
from llm_datadist import LLMConfig
llm_config = LLMConfig()
# Single-process single-device setting method
llm_config.device_id = 0
# Single-process multi-device setting method
# llm_config.device_id = [0, 1]
```

## Return Value

No value is returned under normal conditions.

TypeError or ValueError may be thrown for invalid parameters.

## Constraints

None
