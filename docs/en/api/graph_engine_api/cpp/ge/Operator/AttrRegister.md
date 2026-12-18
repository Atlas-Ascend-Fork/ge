# AttrRegister

<!-- md-trans-meta sourceCommit=7b33f79baf9ac1e451024de448f99663df67c084 translatedAt=2026-12-07T07:13:07.019Z pushedAt=2026-12-16T02:04:46.559Z nl=2 -->

## Applicable Products

Supported on all chips.

## Header File and Library File

- Header file: \#include <graph/operator.h\>
- Library file: libgraph.so

## Function Description

Generic attribute registration API.

## Prototype

```c++
void AttrRegister(const char_t *name, const AttrValue &attr_value)
```

## Parameters

| Name | Input/Output | Description |
| --- | --- | --- |
| name | Input | Attribute name. |
| attr_value | Input | Attribute value. |

## Return Value

None

## Constraints

None
