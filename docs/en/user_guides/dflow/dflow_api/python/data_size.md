# data\_size

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:31:28.259Z pushedAt=2026-12-15T10:46:01.032Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains the length of user\_data.

## Prototype

```python
@property
def data_size(self)
```

## Parameters

None

## Return Value

Returns the length of user\_data.

## Examples

```python
import dataflow as df
graph = df.FlowGraph(...)
user_data_str = "UserData123"
result = graph.fetch_data() # Fetch the result asynchronously.
flowinfo = result[1]
user_data_size = flowinfo.data_size
print(user_data_size)
```

## Constraints

None
