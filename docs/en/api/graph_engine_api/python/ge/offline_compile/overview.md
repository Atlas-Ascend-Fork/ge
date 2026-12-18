# Overview

<!-- md-trans-meta sourceCommit=6fb6490d618ca832d83f4b94003e6b4e14b4eaea translatedAt=2026-12-07T07:30:41.194Z pushedAt=2026-12-16T02:04:46.592Z nl=2 -->

**offline\_compile** module is used for offline graph compilation.

Example of offline graph compilation:

```python
from ge.graph import Graph
from ge.offline_compile import build_initialize, build_finalize, build_model, save_model

# Create a graph.
graph = Graph("test_graph")
# Initialize model building.
build_initialize({"ge.socVersion": "Ascend910B1"})
# Compile the model.
model = build_model(graph, {"input_format": "ND"})
# Save the model.
save_model("sample", model)
# Release model building resources.
build_finalize()
```
