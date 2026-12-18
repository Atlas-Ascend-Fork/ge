# aclmdlRISpecOptimize

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:32:35.909Z pushedAt=2026-12-16T02:04:46.483Z nl=2 -->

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
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/specialization/aclmdlRISpecOptimize_res.md#id1 -->

## Header File

\#include <aclmodel\_specialization.h\>

## Function Description

Performs constant specialization compilation on the kernels in the model and updates the compilation result into the original model.

This API traverses the kernels of the entire model. To perform constant specialization compilation only on a specified scope, use [aclmdlRISpecOptimizeByFlag](aclmdlRISpecOptimizeByFlag.md).

## Prototype

```cpp
aclError aclmdlRISpecOptimize(aclmdlRI modelRI, aclmdlRISpecOptions *options)
```

## Parameters

**Table 1**  API parameters

| Parameter | Input/Output | Description |
| :--- | :---: | :--- |
| modelRI | Input | Model handle to be constant-specialized, which must not be empty. It can be obtained through [aclmdlRICaptureEnd](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/15_model_running_instance_management.md#aclmdlRICaptureEnd). This API updates the model directly without creating a new model. |
| options | Input | Constant specialization compilation configuration. When **nullptr** is passed in, no user compilation options are appended, SuperKernel compilation is not enabled, and compilation is performed serially. For the configuration requirements of each member, see [Table 2](#table-aclmdl-ri-spec-options). |

### aclmdlRISpecOptions

The related structure is defined in `"aclmodel_specialization.h"` and its members are described as follows.

**Table 2**  aclmdlRISpecOptions member description<a id="table-aclmdl-ri-spec-options"></a>

| Parameter | Description |
| :--- | :--- |
| jobs | Reserved configuration for compilation parallelism. In the current version, compilation is fixed to serial mode, and this parameter does not take effect. |
| specCompileOptionCount | Number of general compilation parameter rules. When it is 0, no general compilation parameter rule is configured. |
| specCompileOptions | Specifies the general compilation parameters of each kernel. When **specCompileOptionCount** is not **0**, it must not be empty.<br>Member description:<br>**kernelName**: Used to match the kernel entry name and append compilation options for matching kernels. A complete entry name or a matching pattern can be specified, and it is case-sensitive. A matching pattern supports only letters, digits, underscores, hyphens, `.`, and `*`, and must not start with `*`. In a matching pattern, `.` indicates any single character, and `*` indicates that the preceding character repeats zero or more times. For example, `Add.*` matches kernels whose names start with Add. When nullptr is passed in, all kernels are matched.<br>**compileOptionCount**: Number of elements in the **compileOptions** array. When it is **0**, **compileOptions** is allowed to be empty.<br>**compileOptions**: Array of compilation option strings. When **compileOptionCount** is not **0**, the array must not be empty, and each string must not be a null pointer or an empty string. Each string is passed as a complete parameter without being split. The specific options must be supported by the downstream compiler. |
| enableSK | Whether to enable SuperKernel compilation. **true** indicates enabled, and **false** indicates disabled. When **options** is **nullptr**, it is processed as **false**. |
| specSKFeatureCount | Number of elements in the **specSKFeatures** array. When it is **0**, no additional SuperKernel feature is configured. |
| specSKFeatures | SK compilation feature configuration, which specifies debug and data cache maintenance related compilation options by kernel entry name. When **specSKFeatureCount** is not **0**, it must not be empty, and it takes effect only when **enableSK** is **true**.<br>Member description:<br>**feature**: Feature name, which must not be a null pointer or an empty string, and is case-sensitive. For the features currently processed, see [Table 3](#table-aclmdl-ri-spec-sk-features).<br>**kernelNameCount**: Number of elements in the **kernelNames** array. When it is **0**, no kernel matching list is configured.<br>**kernelNames**: Array of kernel entry name matching patterns. The matching rule is the same as that of **kernelName**. For the feature currently processed, when **kernelNameCount** is not **0**, the array must not be empty, and each pattern must not be a null pointer or an empty string. |
| reserved | Reserved field, which must be set to **0**. |

When multiple general compilation parameter rules match simultaneously, all parameters are appended in the order of the configuration array, without overwriting or deduplication. A rule only configures compilation parameters and does not limit the constant specialization candidate scope in the model.

For example, if the `Add.*` matching rule is configured first and `-g` is appended, and then the `AddCustom.*` matching rule is configured and `-fno-ident` is appended, `AddCustom_0`, which matches both rules, has `-g` and `-fno-ident` appended in sequence.

**Table 3**  SuperKernel features currently processed<a id="table-aclmdl-ri-spec-sk-features"></a>

| Feature Name | Function Description and Configuration Scope |
| --- | --- |
| DEBUG_PER_OP_MAX_CORE_NUM | Enables the SuperKernel debug compilation configuration for matching kernels, which is used to generate kernel debug related code. |
| DCCI_DISABLE_ON_KERNEL | Configures the data cache maintenance (DCCI) disable compilation option for matching kernels. When **kernelNameCount** is not **0**, the GetValue/SetValue cache maintenance compilation option of GlobalTensor is simultaneously configured for all candidate kernels. |

The matched SuperKernel compilation options are deduplicated by complete string, retaining only the first occurrence of each parameter.

## Return Value

The return value type is **aclError**. **ACL_SUCCESS** indicates that the optimization process is complete, and other values indicate failure. When there is no kernel that can be constant-specialized, or when all kernels are skipped, **ACL_SUCCESS** may also be returned.

| Return Value | Description |
| --- | --- |
| ACL_ERROR_INVALID_PARAM | The configuration parameter is invalid or the model handle is empty. |
| ACL_ERROR_BAD_ALLOC | Memory allocation fails or the container length exceeds the limit. |
| ACL_ERROR_FAILURE | Another exception occurs. |

## Constraints

- The model must have completed capture and be in the idle state. During the call, the caller must ensure that there is no concurrent execution, modification, or destruction of the model.
- The same model is only allowed to be optimized by one of **aclmdlRISpecOptimize** and [aclmdlRISpecOptimizeByFlag](aclmdlRISpecOptimizeByFlag.md), and at most once.
- **options** and the arrays and strings it references must remain valid and unchanged during the call. The actual readable length of an array must be consistent with the quantity field, and strings must end with an empty character.
- A kernel must have available constant specialization resource identifiers and parameter information, and must be able to obtain the parameter values required for compilation. Kernels that do not meet the conditions retain the original function. When the constant specialization compilation of a single kernel fails, a warning is recorded and processing continues with other kernels.
- A kernel whose constant specialization compilation succeeds only replaces the function handle of the task and retains the other delivered parameters of the original task. When the model is subsequently run, the values involved in constant specialization must remain unchanged.
- When the compilation artifact fails to load or the corresponding kernel entry cannot be found, the corresponding error code is returned, and the model has not been modified at this point. When task replacement, model update, or resource hosting fails, the corresponding error code is returned, the model may have been modified, and no rollback is performed. On call failure, ERROR-level logs can be viewed to locate the failure stage and the related model or task.
- After the caller obtains the model handle, regardless of whether the optimization succeeds, [aclmdlRIDestroy](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/15_model_running_instance_management.md#aclmdlRIDestroy) must be called when the model is no longer used. After successful optimization, the kernel resources generated by constant specialization compilation are automatically released when the model is destroyed.

## Example

The following snippet demonstrates capturing two `AddCustom` calls and performing constant specialization compilation on the captured model through `aclmdlRISpecOptimize`.

Before the call, [aclInit](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/02_initialization_and_deinitialization.md#aclInit), [aclrtSetDevice](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/04_device_management.md#aclrtSetDevice), and [aclrtCreateStream](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/06_stream_management.md#aclrtCreateStream) must be completed, and the tensors corresponding to x, y, t, and z must be created with input data prepared.

**workspace1**, **workspace2**, and **modelRI** are output parameters. The caller is responsible for capture cleanup and resource release on failure, and must ensure that the memory associated with the tensors and the workspace remain valid before model destruction.

The example function returns **0** to indicate success and **1** to indicate call failure.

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
int OptimizeModelWithAclnn(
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

    // Capture two AddCustom calls on the same stream.
    ASCENDC_CHECK(aclmdlRICaptureBegin(stream, ACL_MODEL_RI_CAPTURE_MODE_THREAD_LOCAL));

    // Second part: Deliver the computation task.
    ASCENDC_CHECK(aclnnAddCustom(workspace1, workspaceSize1, executor1, stream));
    ASCENDC_CHECK(aclnnAddCustom(workspace2, workspaceSize2, executor2, stream));

    ASCENDC_CHECK(aclmdlRICaptureEnd(stream, &modelRI));

    // Perform constant specialization compilation on the captured model.
    ASCENDC_CHECK(aclmdlRISpecOptimize(modelRI, nullptr));
    return 0;
}
```
