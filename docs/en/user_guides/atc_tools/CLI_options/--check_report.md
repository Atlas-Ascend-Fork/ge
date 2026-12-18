# --check\_report

<!-- md-trans-meta sourceCommit=728dfd924485a36434a66fbaae36ad36ba4e2639 translatedAt=2026-12-07T06:10:28.392Z pushedAt=2026-12-15T10:46:00.857Z nl=2 -->

## Applicable Products

<!-- npu="950,A3,910b,910,310p,310b" id2 -->
Supported on all chips.
<!-- end id2 -->

<!-- @ref: ge/res/docs/zh/user_guides/atc_tools/CLI_options/--check_report_res.md#id1 -->

## Function Description

Used to configure the save file path and file name of the pre-check result.

## Related Parameters

[--mode](--mode.md): When graph parsing fails with **--mode=0** or **--mode=7**, or when **--mode=3** performs only pre-check, this parameter specifies the storage path of the pre-check result file.

## Parameter Values

**Parameter value:**
Path and file name of the pre-check result file.

**Parameter value format:**
Path and file name: supports uppercase and lowercase letters (a-z, A-Z), digits (0-9), underscores (\_), hyphens (-), periods (.), and Chinese characters.

**Default value:**
check_result.json is generated in the current directory where the atc command is executed.

## Recommended Configuration and Benefits

None.

## Example

```bash
atc --check_report=$HOME/module/out/check_result.json ...
```

## Constraints

The storage path of the pre-check result file. In addition to setting it through the [--check\_report](--check_report.md) parameter, you can also configure the environment variable ASCEND\_WORK\_PATH. The priority of these methods is as follows: the configuration parameter "--check\_report" > the environment variable ASCEND\_WORK\_PATH > the default storage path (the current directory where the atc command is executed).

For details about the environment variable **ASCEND\_WORK\_PATH**, see [Environment Variable Reference](https://gitcode.com/cann/docs/blob/9.3.0/docs/en/env-vars/README.md).
