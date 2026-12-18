# GetOutputDesc

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:13:42.470Z pushedAt=2026-12-16T02:04:46.560Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File and Library File

- Header file: \#include <graph/operator.h\>
- Library file: libgraph.so

## Function Description

Obtains the TensorDesc of the operator Output by the operator Output name or Output index.

## Prototype

> [!NOTE]
> The API with the string data type will be deprecated in later versions. You are advised to use the API with a non-string data type.

```c++
TensorDesc GetOutputDesc(const std::string &name) const
TensorDesc GetOutputDescByName(const char_t *name) const
TensorDesc GetOutputDesc(uint32_t index) const
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| name | Input | Name of the operator output.<br>If no such operator output name exists, a **TensorDesc** object constructed by default is returned, in which [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/zh/api/README.md) is mainly set to **DT_FLOAT** (float type) and [Format](https://gitcode.com/cann/metadef/blob/9.3.0/docs/zh/api/README.md) is mainly set to **FORMAT_NCHW** (NCHW). |
| index | Input | Index of the operator output.<br>If no such operator output index exists, a **TensorDesc** object constructed by default is returned, in which [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/zh/api/README.md) is mainly set to **DT_FLOAT** (float type) and [Format](https://gitcode.com/cann/metadef/blob/9.3.0/docs/zh/api/README.md) is mainly set to **FORMAT_NCHW** (NCHW). |

## Return Value

**TensorDesc** of the operator Output.

## Constraints

None
