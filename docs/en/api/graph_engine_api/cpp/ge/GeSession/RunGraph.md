# RunGraph

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:04:54.772Z pushedAt=2026-12-16T02:04:46.538Z nl=2 -->

## Header File/Library File

- Header file: \#include <ge/ge\_api\_v2.h\>
- Library file: libge\_runner\_v2.so

## Function Description

Synchronously runs the graph corresponding to the specified ID and outputs the running result.

This API is mutually exclusive with [RunGraphAsync](./RunGraphAsync.md)/[RunGraphWithStreamAsync](./RunGraphWithStreamAsync.md). If [LoadGraph](./LoadGraph.md) is not called to complete graph loading before this API is called, this API automatically calls **LoadGraph** to complete the loading.

## Prototype

```c++
Status RunGraph(uint32_t graph_id, const std::vector<gert::Tensor>& inputs, std::vector<gert::Tensor>& outputs)
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graph_id | Input | ID corresponding to the graph to be run. |
| inputs | Input | Input tensors of the computation graph, which can reside on the Host or on the Device.<br>If the data resides on the Host while execution is on the Device, memory allocation and copy must be performed once for each input when user input enters the data queue. This may cause a performance bottleneck when the inputs are large or numerous. |
| outputs | Output | Output tensors of the computation graph. The user does not need to allocate memory space. After execution completes, GE allocates Host memory and assigns values. |

## Return Value

| Parameter | Type | Description |
| --- | --- | --- |
| - | Status | - **SUCCESS**: The graph runs successfully.<br>  - **FAILED**: The graph fails to run. |

## Constraints

- **inputs** corresponds to the data nodes in the graph. The index attribute of a data node indicates the position of the corresponding data in the **inputs** list. That is, you must ensure that the corresponding data can be obtained from **inputs** according to the **index** attribute of the data node; otherwise, an error is returned. If the graph has no data nodes, **inputs** can be set to empty. The **outputs** is consistent with the user-specified output nodes and the number and order of output ports.
- If the passed tensor data resides on the device, the storage address of the tensor on the device must be 32-byte aligned; otherwise, undefined errors may occur.
