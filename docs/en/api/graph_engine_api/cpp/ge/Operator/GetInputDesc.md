# GetInputDesc

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:13:22.515Z pushedAt=2026-12-16T02:04:46.560Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File and Library File

- Header file: \#include <graph/operator.h\>
- Library file: libgraph.so

## Function Description

Obtains the TensorDesc of the Operator Input by the Input name or Input index.

## Prototype

> [!NOTE]
>The API with the string data type will be deprecated in later versions. You are advised to use the API with a non-string data type.

```c++
TensorDesc GetInputDesc(const std::string &name) const
TensorDesc GetInputDescByName(const char_t *name) const
TensorDesc GetInputDesc(uint32_t index) const
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| name | Input | Operator Input name.<br>If no such operator Input name exists, a **TensorDesc** object constructed by default is returned, in which [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md) is mainly set to **DT_FLOAT** (indicating the float type) and [Format](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md) is mainly set to **FORMAT_NCHW** (indicating NCHW). |
| index | Input | Operator Input index.<br>If no such operator Input index exists, a **TensorDesc** object constructed by default is returned, in which [DataType](https://gitcode.com/cann/metadef/blob/9.3.0/docs/zh/api/README.md) is mainly set to **DT_FLOAT** (indicating the float type) and [Format](https://gitcode.com/cann/metadef/blob/9.3.0/docs/en/api/README.md) is mainly set to **FORMAT_NCHW** (indicating NCHW). |

## Return Value

The TensorDesc of the Operator Input.

## Constraints

None
