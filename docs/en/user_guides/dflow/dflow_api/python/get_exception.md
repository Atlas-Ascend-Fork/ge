# get\_exception

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:43:28.943Z pushedAt=2026-12-15T10:46:01.067Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the exception reported by other UDF nodes.

## Prototype

```python
get_exception(self) -> tuple
```

## Parameters

None

## Return Value

Returns tuple\(bool, int, int\). The meaning of each element in the tuple is as follows.

- The first element in the tuple indicates whether an exception exists: True indicates that an exception exists and is captured successfully, and False indicates that no exception exists.
- The second element in the tuple indicates the error code of the user-defined exception in the captured exception.
- The third element in the tuple indicates the context ID of the user-defined exception in the captured exception. It identifies the reported exception so that other UDFs can identify the specific data batch that generated the exception based on this ID after capturing the exception.

## Exception Handling

None

## Constraints

If exception reporting is not enabled for the dataflow graph through the set\_exception\_catch API, the first element of the return value of this API is false.
