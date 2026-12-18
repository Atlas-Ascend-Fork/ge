# Overview

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:33:42.437Z pushedAt=2026-12-16T02:04:46.598Z nl=2 -->

Utility classes related to Graph Engine (GE) graph modification, such as shape inference, checking whether a node is supported, and some graph optimization utility methods.
The calling example is as follows:

```python
from ge.utils import GeUtils
from ge.graph import Graph, Node

# Shape inference
graph = Graph("my_graph")
# ...build the graph...
GeUtils.infer_shape(graph, [[1, 3, 224, 224], [1, 3, 224, 224]])

# Check whether the node supports execution on the AI Core.
node = graph.get_node("node_name")
is_supported, reason = GeUtils.check_node_support_on_aicore(node)
if is_supported:
    print("The node is supported on AICore")
else:
    print(f"The node is not supported on AICore, reason: {reason}")
```
