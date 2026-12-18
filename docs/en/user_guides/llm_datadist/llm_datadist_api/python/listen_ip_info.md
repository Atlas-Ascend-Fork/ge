# listen\_ip\_info

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:36:24.051Z pushedAt=2026-12-15T10:46:01.175Z nl=2 -->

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

Sets the cluster listening information on the PROMPT side, corresponding to the underlying llm.listenIpInfo configuration item.

## Prototype

```python
listen_ip_info(listen_ip_info)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| listen_ip_info | str | Set to the IP address and port on the device side. One or more entries can be configured. When multiple entries are configured, separate them with semicolons.<br><br>  - In the single-process single-card scenario, configure one entry, for example: **192.168.1.1:26000**.<br>  - In the single-process multi-card scenario, configure multiple entries, for example: **192.168.1.1:26000;192.168.1.2:26000**. |

## Examples

```python
from llm_datadist import LLMConfig
llm_config = LLMConfig()
# single-process single-card settings method
llm_config.listen_ip_info = "192.168.1.1:26000"
# single-process multi-card settings method
# llm_config.listen_ip_info = "192.168.1.1:26000;192.168.1.2:26000"
```

## Return Value

No value is returned under normal conditions.

TypeError or ValueError may be thrown for invalid parameters.

## Constraints

None
