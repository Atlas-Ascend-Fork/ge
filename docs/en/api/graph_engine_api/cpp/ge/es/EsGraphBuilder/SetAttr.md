# SetAttr

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:00:52.244Z pushedAt=2026-12-16T02:04:46.528Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File/Library File

- Header file: \#include <ge/es\_graph\_builder.h\>
- Library file: libeager\_style\_graph\_builder\_base.so, libeager\_style\_graph\_builder\_base\_static.a

## Function Description

Sets the type attribute of the graph.

## Prototype

- Set the int64 type attribute of the graph.

    ```c++
    Status SetAttr(const char *attr_name, int64_t value)
    ```

- Set the string type attribute of the graph.

    ```c++
    Status SetAttr(const char *attr_name, const char *value)
    ```

- Set the boolean type attribute of the graph.

    ```c++
    Status SetAttr(const char *attr_name, bool value)
    ```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| attr_name | Input | Attribute name. |
| value | Input | Attribute value. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | Status | SUCCESS: Operation succeeded \<br> Otherwise: Operation failed |

## Constraints

None

## Examples

```c++
EsGraphBuilder builder("test_graph");
builder.SetAttr("int64_attr", static_cast<int64_t>(10));
```
