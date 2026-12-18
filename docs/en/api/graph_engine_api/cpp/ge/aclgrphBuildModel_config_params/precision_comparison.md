# Precision Comparison

<!-- md-trans-meta sourceCommit=728dfd924485a36434a66fbaae36ad36ba4e2639 translatedAt=2026-12-07T06:50:37.043Z pushedAt=2026-12-16T02:04:46.509Z nl=2 -->

## QUANT\_DUMPABLE

Whether to collect the dump data of quantization operators. The options parameter that this parameter actually corresponds to is `ge.quant_dumpable`.

When performing precision locating by referring to the "Model Inference \> Precision/Performance Optimization \> Model Inference Precision Improvement Suggestions" section in [Application Development Programming Guide](https://gitcode.com/cann/docs/blob/9.3.0/docs/zh/app-dev/c/00_acl_cpp_dev.md), if an AMCT-quantized model exists, the input and output of quantization operators may be optimized during graph compilation when the model is converted into an OM offline model, thereby affecting the export of quantization operator dump data. For example, for two quantized convolution computations, the intermediate output is optimized into the int8 quantized output.

The QUANT\_DUMPABLE parameter is introduced for this purpose. After this parameter is configured, the input and output of quantization operators are not fused, and transdata operators are inserted to restore the format of the original model, thereby enabling the collection of quantization operator dump data.

**Parameter values:**

- **0**: (Default value) The input and output of quantization operators may be optimized during graph compilation, in which case the dump data of quantization operators cannot be obtained.
- **1**: After this configuration is enabled, the collection of quantization operator dump data is ensured.

**Configuration example:**

```c++
{ge::ir_option::QUANT_DUMPABLE, "1"}
```

**Applicable Products:**

Supported on all chips.
