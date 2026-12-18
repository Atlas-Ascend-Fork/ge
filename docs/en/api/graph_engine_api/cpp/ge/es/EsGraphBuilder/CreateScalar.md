# CreateScalar

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T06:59:33.960Z pushedAt=2026-12-16T02:04:46.526Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Creates a scalar constant.

## Prototype

- Creates a scalar constant of the int64 type.

    ```c++
    EsTensorHolder CreateScalar(int64_t value)
    ```

- Create a scalar constant of the int32 type.

    ```c++
    EsTensorHolder CreateScalar(int32_t value)
    ```

- Create a scalar constant of the uint64 type.

    ```c++
    EsTensorHolder CreateScalar(uint64_t value)
    ```

- Create a scalar constant of the uint32 type.

    ```c++
    EsTensorHolder CreateScalar(uint32_t value)
    ```

- Create a scalar constant of the float type.

    ```c++
    EsTensorHolder CreateScalar(float value)
    ```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| value | Input | Scalar value. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | EsTensorHolder | Returns the created scalar tensor holder; on failure, returns an invalid **EsTensorHolder**. |

## Constraints

None

## Examples

```c++
EsGraphBuilder builder("test_graph");
auto s1 = builder.CreateScalar(int64_t(42));
```
