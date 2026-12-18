# is\_log\_enable

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:48:35.553Z pushedAt=2026-12-15T10:46:01.081Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Queries whether the log of the corresponding level and type is enabled.

## Prototype

```python
is_log_enable(self, log_type: fw.FlowFuncLogType, log_level: fw.FlowFuncLogLevel) -> bool
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| log_type | Input | Log type. The value can be:<br><br>  - DEBUG_LOG<br>  - RUN_LOG |
| log_level | Input | Log level. The value can be:<br><br>  - DEBUG<br>  - INFO<br>  - WARN<br>  - ERROR |

## Return Value

- True: Enabled
- False: Disabled

## Exception Handling

None.

## Constraints

None.
