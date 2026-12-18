# user\_data

<!-- md-trans-meta sourceCommit=abc081420c9f8dbc57e62d89634dc4ae3d917e68 translatedAt=2026-12-07T07:58:16.903Z pushedAt=2026-12-15T10:46:01.107Z nl=2 -->

## Applicable Products

<!-- npu="A3" id1 -->
- Atlas A3 products: Supported
<!-- end id1 -->
<!-- npu="910b" id2 -->
- Atlas A2 products: Supported
<!-- end id2 -->

## Function Description

Obtains user information.

## Prototype

```python
@property
def user_data(self)
```

## Parameters

None

## Return Value

Returns the **user\_data** object as a property.

## Examples

```python
import dataflow as df
graph = df.FlowGraph(...)
user_data_str = "UserData123"
result = graph.fetch_data() # Fetch the result asynchronously.
flowinfo = result[1]
fetch_user_data = flowinfo.user_data[0:len(user_data_str)]
name = fetch_user_data.decode('utf-8')
print(name)
```

## Constraints

None
