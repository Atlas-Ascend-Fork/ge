# aclmdlRISpecScopeEnd

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:33:59.707Z pushedAt=2026-12-16T02:04:46.483Z nl=2 -->

## Applicable Products

<!-- npu="950" id3 -->
- Ascend 950PR&950DT products: Supported
<!-- end id3 -->
<!-- npu="A3" id4 -->
- Atlas A3 products: Supported
<!-- end id4 -->
<!-- npu="910b" id5 -->
- Atlas A2 products: Supported
<!-- end id5 -->
<!-- npu="310b" id6 -->
- Atlas 200I/500 A2 inference products: Not supported
<!-- end id6 -->
<!-- npu="310p" id7 -->
- Atlas inference products: Not supported
<!-- end id7 -->
<!-- npu="910" id9 -->
- Atlas training products: Not supported
<!-- end id9 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/specialization/aclmdlRISpecScopeEnd_res.md#id1 -->

## Header File

\#include <aclmodel\_specialization.h\>

## Function Description

Delivers the constant-folding scope end marker in a specified stream. Used together with [aclmdlRISpecScopeBegin](aclmdlRISpecScopeBegin.md), it limits the task scope processed by [aclmdlRISpecOptimizeByFlag](aclmdlRISpecOptimizeByFlag.md).

## Prototype

```cpp
aclError aclmdlRISpecScopeEnd(aclrtStream stream)
```

## Parameters

**Table 1**  API parameters

| Parameter | Input/Output | Description |
| :--- | :---: | :--- |
| stream | Input | Stream handle to which the end marker is delivered. It cannot be null. |

## Return Value

The return value type is **aclError**. **ACL_SUCCESS** indicates that the pre-checks are complete and the marker delivery has been attempted, but does not indicate that device execution is complete. Synchronous errors during delivery are recorded in logs.

| Return Value | Description |
| --- | --- |
| ACL_ERROR_INVALID_PARAM | Stream is null, or a parameter is invalid. |
| ACL_ERROR_FEATURE_UNSUPPORTED | The current architecture does not support delivering scope markers. |
| ACL_ERROR_BAD_ALLOC | Memory allocation fails or the container length exceeds the limit. |
| ACL_ERROR_FAILURE | Another exception occurs. |

On failure to query the current device or device architecture, the corresponding underlying error code is returned.

## Constraints

- This API must be called during model capture, and the stream passed in must be the one participating in that capture. This API does not check the capture state of the stream.
- A start marker and its corresponding end marker must be used in pairs within the same model capture. The scope is determined by the model task sequence. The start and end markers can be in different streams, and kernels on all streams within the scope participate in constant folding candidate selection.
- This API only delivers the end marker and does not check whether a corresponding start marker exists. [aclmdlRISpecOptimizeByFlag](aclmdlRISpecOptimizeByFlag.md) checks the pairing. If there is an extra end marker or an unclosed start marker, that optimization API returns **ACL_ERROR_INVALID_PARAM**.
- Multiple scopes and nested scopes are supported. After the end marker closes an inner scope, subsequent tasks still belong to the outer scope that has not been closed. If there is no outer scope, subsequent tasks do not belong to a constant-folding scope until the next start marker.
- If there is no compute task between the start and end markers, no constant-folding candidate is generated. The markers themselves do not participate in constant-folding compilation, and kernels within the scope must still meet the constant-folding conditions.
- The scope applies only to [aclmdlRISpecOptimizeByFlag](aclmdlRISpecOptimizeByFlag.md). [aclmdlRISpecOptimize](aclmdlRISpecOptimize.md) does not limit the constant-folding scope by scope.

## Example

The following snippet demonstrates using `aclmdlRISpecScopeEnd` to mark the end of the constant-folding compilation scope after the second `AddCustom` call.

Before the call, complete [aclInit](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/02_initialization_and_deinitialization.md#aclInit), [aclrtSetDevice](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/04_device_management.md#aclrtSetDevice), and [aclrtCreateStream](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/06_stream_management.md#aclrtCreateStream), create the tensors corresponding to x, y, t, and z, and prepare the input data.

**workspace1**, **workspace2**, and **modelRI** are output parameters. The caller is responsible for capture cleanup and resource release on failure, and must ensure that the memory associated with the tensors and the workspace remain valid until the model is destroyed.

The example function returns **0** on success and **1** on call failure.

```cpp
#include "acl/acl.h"
#include "aclmodel_specialization.h"
#include "aclnn_add_custom.h"
#include <cstdio>

#define ASCENDC_CHECK(expr)                                                           \
    do {                                                                             \
        const auto checkRet = (expr);                                                 \
        if (checkRet != 0) {                                                          \
            std::fprintf(stderr, "%s failed: %d\n", #expr, static_cast<int>(checkRet)); \
            return 1;                                                                \
        }                                                                            \
    } while (false)

// x and y are inputs, t is the intermediate result, and z is the output.
// The two AddCustom calls compute t = x + y and z = t + y in sequence.
int EndScopeWithAclnn(
    const aclTensor *x, const aclTensor *y,
    const aclTensor *t, const aclTensor *z,
    aclrtStream stream, void *&workspace1, void *&workspace2,
    aclmdlRI &modelRI)
{
    uint64_t workspaceSize1 = 0;
    uint64_t workspaceSize2 = 0;
    aclOpExecutor *executor1 = nullptr;
    aclOpExecutor *executor2 = nullptr;
    workspace1 = nullptr;
    workspace2 = nullptr;
    modelRI = nullptr;

    // First part: Obtain the workspace size and executor.
    ASCENDC_CHECK(aclnnAddCustomGetWorkspaceSize(x, y, t, &workspaceSize1, &executor1));
    ASCENDC_CHECK(aclnnAddCustomGetWorkspaceSize(t, y, z, &workspaceSize2, &executor2));

    if (workspaceSize1 > 0) {
        ASCENDC_CHECK(aclrtMalloc(&workspace1, workspaceSize1, ACL_MEM_MALLOC_NORMAL_ONLY));
    }
    if (workspaceSize2 > 0) {
        ASCENDC_CHECK(aclrtMalloc(&workspace2, workspaceSize2, ACL_MEM_MALLOC_NORMAL_ONLY));
    }

    // Capture two AddCustom calls in the same stream.
    ASCENDC_CHECK(aclmdlRICaptureBegin(stream, ACL_MODEL_RI_CAPTURE_MODE_THREAD_LOCAL));

    // The first AddCustom is outside the scope.
    ASCENDC_CHECK(aclnnAddCustom(workspace1, workspaceSize1, executor1, stream));

    ASCENDC_CHECK(aclmdlRISpecScopeBegin(stream));

    // The second AddCustom is within the scope.
    ASCENDC_CHECK(aclnnAddCustom(workspace2, workspaceSize2, executor2, stream));

    ASCENDC_CHECK(aclmdlRISpecScopeEnd(stream));

    ASCENDC_CHECK(aclmdlRICaptureEnd(stream, &modelRI));

    // Perform constant folding compilation on the kernels within the scope.
    ASCENDC_CHECK(aclmdlRISpecOptimizeByFlag(modelRI, nullptr));
    return 0;
}
```
