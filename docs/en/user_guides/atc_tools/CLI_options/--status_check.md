# --status\_check

<!-- md-trans-meta sourceCommit=728dfd924485a36434a66fbaae36ad36ba4e2639 translatedAt=2026-12-07T06:34:36.352Z pushedAt=2026-12-15T10:46:00.884Z nl=2 -->

## Applicable Products

<!-- npu="950" id2 -->
- Ascend 950PR&950DT products: Not supported
<!-- end id2 -->

<!-- npu="A3" id3 -->
- Atlas A3 products: Not supported
<!-- end id3 -->

<!-- npu="910b" id4 -->
- Atlas A2 products: Not supported
<!-- end id4 -->

<!-- npu="310b" id5 -->
- Atlas 200I/500 A2 inference products: Supported
<!-- end id5 -->

<!-- npu="310p" id6 -->
- Atlas inference products: Supported
<!-- end id6 -->

<!-- npu="910" id7 -->
- Atlas training products: Supported
<!-- end id7 -->

<!-- @ref: ge/res/docs/zh/user_guides/atc_tools/CLI_options/--status_check_res.md#id1 -->

## Function Description

Controls whether overflow detection logic is inserted when compiling an operator.

If the model computation precision is abnormal and is suspected to be caused by operator overflow, this parameter can be enabled during the compilation phase to add overflow detection logic, and then the model can be recompiled for troubleshooting.

## Related Parameters

- When using this parameter, it is recommended to use it in conjunction with the [--op\_debug\_level](--op_debug_level.md) parameter, so that in the generated operator **\*.cce** file, you can view whether overflow detection logic has been added. A code sample with overflow detection logic added is as follows:

    ```c++
      if (status_overflow[0]) {
        xxxxxx
    }
    ```

## Parameter Values

- **0**: (default) Overflow detection is disabled, and overflow detection logic is not inserted when compiling the operator.
- **1**: Overflow detection is enabled, and overflow check logic is inserted when compiling the operator.

## Example

```bash
atc --status_check=1 ...
```

## Constraints

Using the [--status\_check](--status_check.md) parameter only adds overflow detection logic to the operator **\*.cce** file generated after model compilation. To view which operators have overflow, use the **aclInit** API provided during model inference, and enable the "dump\_debug" switch in the JSON configuration file of the API input parameter. For details about the API, see the "Initialization and Deinitialization \> aclInit" section in [Runtime API Reference](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/README.md).
