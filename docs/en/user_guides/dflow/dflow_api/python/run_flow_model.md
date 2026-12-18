# run\_flow\_model

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:52:15.798Z pushedAt=2026-12-15T10:46:01.090Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Synchronously execute the specified model.

## Prototype

```python
run_flow_model(self, model_key:str, input_msgs: List[FlowMsg], timeout: int) -> Tuple[int, FlowMsg]
```

## Parameters

| Parameter | Input/Output | Description |
| --- | --- | --- |
| model_key | Input | Key of the specified model. When DataFlow is developed in C++, this key is the same as the name specified in AddInvokedClosure. |
| input_msgs | Input | Input provided to the model. |
| timeout | Input | Timeout for waiting for model execution, in ms. -1 indicates no timeout. |

## Return Value

- 0: SUCCESS
- other: FAILED. For details, see [UDF Error Codes](udf-error-code.md).

## Exception Handling

None

## Constraints

None
