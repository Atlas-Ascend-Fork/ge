# InferShapeFuncRegister Constructor and Destructor

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:11:25.350Z pushedAt=2026-12-16T02:04:46.557Z nl=2 -->

## Header File

\#include <graph/operator\_factory.h\>

## Function Description

Constructor and destructor of **InferShapeFuncRegister**.

## Prototype

> [!NOTE]
>APIs with the string data type will be deprecated in later versions. It is recommended to use APIs with a non-string data type.

```c++
InferShapeFuncRegister (const std::string &operator_type, const InferShapeFunc &infer_shape_func)
InferShapeFuncRegister(const char *const operator_type, const InferShapeFunc &infer_shape_func)
~ InferShapeFuncRegister()
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| operator_type | Input | Operator type. |
| infer_shape_func | Input | Operator **InferShape** function. |

## Return Value

The **InferShapeFuncRegister** constructor returns an object of type **InferShapeFuncRegister**.

## Constraints

This API registers the operator InferShape function. It is referenced by other header files and is generally not called directly by operator developers.
