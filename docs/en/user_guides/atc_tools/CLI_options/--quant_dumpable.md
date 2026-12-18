# --quant\_dumpable

<!-- md-trans-meta sourceCommit=728dfd924485a36434a66fbaae36ad36ba4e2639 translatedAt=2026-12-07T06:31:53.104Z pushedAt=2026-12-15T10:46:00.879Z nl=2 -->

## Applicable Products

Supported on all chips

## Function Description

Whether to collect the dump data of quantized operators.

When performing precision locating by referring to the "Model Inference \> Precision/Performance Optimization \> Model Inference Precision Improvement Suggestions" section in [Application Development Programming Guide](https://gitcode.com/cann/docs/blob/9.3.0/docs/en/app-dev/c/00_acl_cpp_dev.md), if a model quantized by AMCT exists, the graph compilation process may optimize the inputs and outputs of quantized operators when the model is converted into an offline OM model, thereby affecting the export of the dump data of quantized operators. For example, for two quantized convolution computations, the intermediate output is optimized into an int8 quantized output.

For this reason, the **--quant\_dumpable** parameter is introduced. After this parameter is configured, the inputs and outputs of quantized operators are not fused, and a transdata operator is inserted to restore the format of the original model, thereby enabling the collection of the dump data of quantized operators.

## Parameter Values

- **0**: (default value) During graph compilation, the inputs and outputs of quantized operators may be optimized, in which case the dump data of quantized operators cannot be obtained.
- **1**: After this configuration is enabled, the collection of the dump data of quantized operators is ensured.

## Recommended Configuration and Benefits

When data dump is enabled, it is recommended that this parameter be set to **1** to ensure that the dump data of quantized operators can be collected.

## Example

```bash
atc --quant_dumpable=1 ...
```
