# aclopSetKernelWorkspaceSizes

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:24:45.856Z pushedAt=2026-12-16T02:04:46.461Z nl=2 -->

## Applicable Products

<!-- npu="950" id944 -->
- Ascend 950PR&950DT products: Not supported
<!-- end id944 -->
<!-- npu="A3" id945 -->
- Atlas A3 products: Supported
<!-- end id945 -->
<!-- npu="910b" id946 -->
- Atlas A2 products: Supported
<!-- end id946 -->
<!-- npu="310b" id947 -->
- Atlas 200I/500 A2 inference product: Supported
<!-- end id947 -->
<!-- npu="310p" id948 -->
- Atlas inference products: Supported
<!-- end id948 -->
<!-- npu="910" id949 -->
- Atlas training products: Supported
<!-- end id949 -->
<!-- @ref: ge/res/docs/zh/api/graph_engine_api/c/acl/aclopSetKernelWorkspaceSizes_res.md#id1 -->

## Function Description

In dynamic shape scenarios, this API sets the operator Workspace parameters. It is an optional API and can be selected based on the operator case.

## Prototype

```c
aclError aclopSetKernelWorkspaceSizes(aclopKernelDesc *kernelDesc, int numWorkspaces, size_t *workspaceSizes)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| kernelDesc | Input | Kernel descriptor cache, a pointer of the aclopKernelDesc type.<br>typedef struct aclopKernelDesc aclopKernelDesc; |
| numWorkspaces | Input | Number of workspaces. |
| workspaceSizes | Input | Pointer to the array of workspace sizes. |

## Return Value

Returns 0 on success; otherwise, returns a failure value. See [aclError](aclError.md).
