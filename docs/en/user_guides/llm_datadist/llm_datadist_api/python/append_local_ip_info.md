# append\_local\_ip\_info

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T08:29:55.318Z pushedAt=2026-12-15T10:46:01.157Z nl=2 -->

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

Adds local cluster IP information.

## Prototype

```python
append_local_ip_info(self, ip: Union[str, int], port: int)
```

## Parameters

| Parameter | Data Type | Value Description |
| --- | --- | --- |
| ip | Union[str, int] | IP address of the local cluster Device card. |
| port | int | Port of the local cluster Device card. |

## Examples

```python
llm_cluster = LLMClusterInfo()
llm_cluster.append_local_ip_info("1.1.1.1", 10000)
```

## Return Value

No value is returned under normal conditions.

TypeError or ValueError may be thrown for invalid parameters.

## Constraints

None
