# InferSymbol

<!-- md-trans-meta sourceCommit=07d14fce4f58faf43cae487d6713bb2f69e8ec18 translatedAt=2026-12-07T07:21:41.638Z pushedAt=2026-12-16T02:04:46.576Z nl=2 -->

## Applicable Products

Supported on all chips. This API is executed during the host-side graph compilation phase and does not involve chip-specific branches.

## Header File/Library File

- Header file: **\#include <graph/custom\_op.h\>**
- Library file: **libgraph.so**
- Symbolization context header file: `exe_graph/runtime/infer_symbol_context.h`

## Function Description

A symbolic derivation function that derives the output at compile time based on the input symbol shape and optional symbol values. The input symbol shape is described by `SymbolShape`, whose dimensions are constants or `Expression`; the symbol values of data-dependent inputs can be obtained through `SymbolTensor`.

## Prototype

```c++
virtual graphStatus InferSymbol(gert::InferSymbolContext *ctx) = 0
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| ctx | Input | Symbolic derivation context, from which the input symbol shape/tensor and attributes can be read, and to which the output symbol shape/tensor can be written. The input symbol may be a null pointer. |

## Return Value

| Return Value | Description |
| --- | --- |
| GRAPH_SUCCESS | Complete output symbol information has been provided. The framework adopts and writes back the result of this call. The symbol shape of every output must be written before returning; a scalar is represented by `SetDimNum(0)`. Symbol values need to be set only for data-dependent output scenarios. |
| GRAPH_NOT_CHANGED | No symbol information is provided this time. The framework discards all writes from this call and directly degrades to static shape, without falling back to the built-in symbolic derivation; it does not mean that the output equals the input. |
| Other values | Derivation fails, graph compilation is interrupted, and the error log contains the node name and op type. |

## Constraints

- When the input symbol is missing, a null check must be performed. If derivation cannot continue, return `GRAPH_NOT_CHANGED`; when passing through the shape, the output must be written explicitly.
- `EXPECT_SYMBOL_*` only changes the derivation branch and generates a guard; if `ASSERT_SYMBOL_*` fails, it returns `GRAPH_PARAM_INVALID` and interrupts compilation.
- The callback is executed synchronously on the symbolization pass thread and must not hold objects or pointers from the context across nodes.
- The language-agnostic `SymbolicInferOp` takes precedence over macro-based/OpDef-based field registration; when both are present, this API is used.
- Not implementing this API does not affect the other compilation and execution capabilities of the operator.

## Example

```cpp
class AddCustom : public SymbolicInferOp {
 public:
  graphStatus InferSymbol(gert::InferSymbolContext *ctx) override {
    const auto *x = ctx->GetInputSymbolShape(0);
    auto *out = ctx->GetOutputSymbolShape(0);
    if (x == nullptr || out == nullptr) {
      return GRAPH_NOT_CHANGED;
    }
    *out = *x;
    return GRAPH_SUCCESS;
  }
};

REG_AUTO_MAPPING_OP(AddCustom);
```
