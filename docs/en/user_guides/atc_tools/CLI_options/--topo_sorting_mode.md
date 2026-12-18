# --topo\_sorting\_mode

<!-- md-trans-meta sourceCommit=0c60069b23143956a305a6f6ca6d162dfcf2486e translatedAt=2026-12-07T06:36:33.200Z pushedAt=2026-12-15T10:46:00.884Z nl=2 -->

## Applicable Products

Supported on all chips.

## Function Description

Different graph traversal modes that can be selected when compiling operators in graph mode.

## Related Parameters

None

## Parameter Values

- **0**: Breadth First Search (BFS), a breadth-first traversal strategy. It is a search algorithm similar to DFS. Starting from a state, it searches all reachable states. Unlike DFS, BFS traverses layer by layer.
- **1**: (default) Depth First Search (DFS), a depth-first traversal strategy. It is a search algorithm that starts from a state and keeps transitioning to new states until no further transition is possible, then backtracks to the previous state and continues transitioning to other states, repeating this process until the final solution is found.
- **2**: Reverse DFS (RDFS), a reverse depth-first traversal strategy.
- **3**: StableRDFS, a stable topological order strategy. For existing operators in the graph, it does not change their computation order. For newly added operators in the graph, it uses the RDFS traversal strategy.

## Recommended Configuration and Benefits

None.

## Example

```bash
atc --topo_sorting_mode=3 ...
```

## Constraints

If a custom knowledge base path is loaded during model conversion, the change to the graph traversal mode may affect the tuning result. It is recommended that tuning be performed again. For details, see [Ascend Optimization Engine (AOE)](https://www.hiascend.com/document/detail/en/CANNCommunityEdition/930/devaids/aoe/auxiliarydevtool_aoe_0001.html).
