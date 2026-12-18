# Overview

<!-- md-trans-meta sourceCommit=07d14fce4f58faf43cae487d6713bb2f69e8ec18 translatedAt=2026-12-07T07:21:48.548Z pushedAt=2026-12-16T02:04:46.574Z nl=2 -->

The symbolic derivation capability API for custom operators, applicable to scenarios where symbolic shape and symbolic value derivation is performed at compile time for dynamic shape graphs. After this API is implemented, GE automatically discovers the capability through `CustomOpCast<SymbolicInferOp>`, with no additional callback registration required.

This API and its examples must be used with a GE/metadef version that includes `SymbolicInferOp`, `InferSymbolContext`, and the corresponding symbolization types. Older versions may only guarantee that the operator SO loads successfully, and the API capability may not take effect.

## Header File to Include

```c++
#include <graph/custom_op.h>
```

The symbolic derivation context is defined in `exe_graph/runtime/infer_symbol_context.h`.

## Public Member Functions

```c++
virtual graphStatus InferSymbol(gert::InferSymbolContext *ctx) = 0
```
