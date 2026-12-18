# run\_graph\_with\_stream\_async

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T07:33:07.797Z pushedAt=2026-12-16T02:04:46.598Z nl=2 -->

## Function Description

Asynchronously runs a graph.

## Prototype

```python
run_graph_with_stream_async(graph_id: int, stream: int, inputs: List[Tensor]) -> List[Tensor]
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| graph_id | Input | Graph ID. |
| stream | Input | Stream on which the graph runs. |
| inputs | Input | List of input tensors, which are memory spaces on the device. |

## Return Value

Returns a list of output tensors, which are memory spaces on the device.

## Constraints

- If **graph_id** is not an integer, a TypeError is thrown.
- If **stream** is not an integer, a TypeError is thrown.
- If any element in **inputs** is not of the Tensor type, a TypeError is thrown.
- If the execution fails, a RuntimeError is thrown.
- Before calling this API, create a stream through the **acl.rt.create\_stream\(\)** API provided by acl. Only the scenario where the stream is the default context is supported. Before obtaining the output run result, ensure that the tasks on the stream have been executed through the **acl.rt.synchronize\_stream** API. For details about the API, see "[Stream Management](https://gitcode.com/cann/runtime/blob/9.3.0/docs/en/api_ref/README.md)".
