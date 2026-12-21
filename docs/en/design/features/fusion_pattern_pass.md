# Fusion Pattern Pass Mechanism

## 1. What Problems Do These Passes Solve

When GE compiles a model, the input is a computation graph. Each node in the graph is an operator, and the edges between nodes represent which operator a Tensor flows from to which operator.

The goal of Fusion Pattern Pass is straightforward: **find a small structure in the graph that matches a rule, then replace that structure with another equivalent structure**.

For example, if there is a `MatMul + Add` segment in the graph:

```text
a ----\
        MatMul ----\
b ----/            Add ---- out
c ----------------/
```

If the target hardware can perform the same computation in one go with `GEMM`, it can be replaced with:

```text
a ----\
b ----- GEMM ---- out
c ----/
```

Another example: if the graph has `Add(x, 0)`, its output is equivalent to `x`, so it can be directly replaced with `x`. Such optimizations don't change the model semantics, but can reduce the number of operators, reduce intermediate Tensor reads/writes, or transform the graph into a form that's easier for the backend to execute efficiently.

GE provides two common interfaces:

| Interface | Applicable Scenarios | Intuitive Understanding |
|------|----------|----------|
| `PatternFusionPass` | Match a subgraph segment, then replace with another subgraph segment | "Find a local graph of this shape, then replace it entirely" |
| `DecomposePass` | Match a single operator, then replace with a subgraph composed of multiple operators | "Split a complex operator into several basic operators" |

Python and C++ implementations differ, but the underlying mechanism is the same: GE runs passes during the compilation phase to complete matching, filtering, replacement, and reconnection.

Development Guides:

- [Python Fusion Pass Development Guide](../../../../examples/fusion_pass/python_fusion_pass_development_guide_en.md)
- [C++ Fusion Pass Development Guide](../../../../examples/fusion_pass/cpp_fusion_pass_development_guide_en.md)


## 2. How a PatternFusionPass Executes

A single `PatternFusionPass` execution can be broken into five steps:

```text
Define pattern -> Match in target graph -> Filter by conditions -> Generate replacement -> Replace and reconnect edges
```

### 2.1 Define pattern

A `pattern` is a very small template graph used to express "what I want to find in the real graph".

Take `Add(x, 0)` as an example, the pattern only needs to express:

```text
External input x ----\
                       Add ---- pattern output
Constant input 0 ----/
```

Here "external input" is not a fixed real node, but a placeholder. During matching, GE will map the Tensors connected to the outside of this structure in the real graph to this placeholder.

### 2.2 Match in target graph

GE will search the real graph for isomorphic structures using the pattern. It can be understood as:

1. The types of regular operators in the pattern must match the operator types in the real graph.
2. Data edges in the pattern must have corresponding connections in the real graph.
3. The input and output boundaries of the pattern must be complete so the real graph remains connected after replacement.

After successful matching, GE generates a `MatchResult`. It records the real nodes, real edges, and actively captured Tensors in this match.

### 2.3 Filter with MeetRequirements

Topological matching only indicates "the shape looks right", not necessarily "can be replaced".

For example, `Add(x, Const)` topology can match all "input plus constant" structures, but only when the constant value equals 0 can it be replaced with `x`. This judgment should be placed in `MeetRequirements`.

`MeetRequirements` returns:

- `true`: This match satisfies the conditions and can proceed to replacement.
- `false`: Skip this match and continue searching for the next one.

After `MeetRequirements` passes and before calling `Replacement`, GE will run a fusibility pre-check on the matched node set via `GraphFuseInspectorUtils::CanFuse` (`pattern_fusion_run.cc`). The pre-check covers three categories of conditions; if any is not satisfied, this match is skipped and scanning continues to the next one:

- All nodes belong to the same graph (consistent owner graph);
- Execution context attributes do not conflict among the nodes (`IsSupportFuse`: stream label `_user_stream_label`, super kernel scope/options, core counts, and determinism switch/level must be consistent; determinism attributes must also be well-formed);
- The replacement will not cause a cycle (`WillCauseCycleIfFuse` local cycle detection).

Additionally, under DEBUG log level, a topological sort is performed on the entire graph after replacement as a safety net to prevent graphs with cycles from leaking into subsequent passes (`pattern_fusion_run.cc`).

#### 2.3.1 Matching performance mechanisms

`RunPatternFusion` (the V1/V2 shared main loop) has the following built-in compile-time performance mechanisms that do not change matching or replacement semantics:

- **Pass-level OpType index** (`PassFusionIndex`): built once per pass per graph at the loop entry, shared by all patterns and all `MatchNext()` calls. After a successful replacement, nodes actually moved into the target graph are returned by the internal replace entry (`ReplaceSubgraphWithValidatedBoundary`) and appended to the index incrementally; subsequent `MatchNext()` calls collect candidates from new nodes only instead of rescanning the whole graph. Candidate ordering is identical to a full rescan; the external `PatternMatcher` class keeps its existing per-`MatchNext()` full-rescan behavior.
- **Type pre-pruning**: if the op type of any pattern output node does not exist in the target graph, the pattern can never match and its matching flow is skipped entirely (no matcher construction, no pattern validation); fusion statistics are still reported (match/effect = 0). The pruning direction is conservative: a type existing with deleted nodes only results in not pruning (later filtered by validity checks), never in wrongly pruning.
- **Python pass pattern cache**: `PythonPatternFusionPassAdapter` caches the result of the first cross-boundary `Patterns()` callback and reuses it for the executor lifetime (root graph + all subgraphs, 1+N Runs); a failed callback does not populate the cache and is retried on the next Run. A successful callback returning an empty set does populate the cache — deliberately different from the "empty set is not cached" rule of the C++ `PatternCache`: this cache lives only for the executor lifetime (pass configuration does not change within one compilation), so an empty set is a final answer, whereas the process-level cache must allow a later registration/configuration to fill the set.
- **C++ pass process-level pattern cache**: `PatternCache` caches C++ pass `Patterns()` results keyed by pass_name, built at most once per GE initialization cycle and reused across Runs (cleared at GELib::Finalize; the registry's name uniqueness guarantees one definition per name; an empty pattern set is not cached, preserving retry semantics). **The `Patterns()` contract is thereby tightened to "at most once per GE initialization cycle"** and must return a constant template graph independent of the target graph. Cache construction runs outside the global lock; concurrent first builds of the same key are coordinated by that key's own state, while different keys do not block each other. A same-key re-entry from `Patterns()` returns an empty set instead of waiting on itself. Each pattern graph is topologically sorted once before the entry is published (`TopologicalSorting()` rewrites the graph), so cached patterns are read-only for all compile threads afterwards. If sorting, IR definition recovery or output validation fails, the entry is not published, `Run` returns FAILED, and a later Run with the same name rebuilds it. The pattern-side read-only index is no longer held inside the pattern object or in a process-level registry: `RunPatternFusion` builds it once per pattern per Run after type pre-pruning (pruned patterns build nothing) and passes it to that pattern's matcher, which shares it across all of its `MatchResult` objects; the matching hot path does not query a global table or take a global lock. When IR attribute matching is enabled, pattern-side IR definition recovery completes once before the cache entry is published (C++ path; both `PatternFusionPass` and `PatternFusionPassV2` decide by `IsEnableIrAttrMatch()`) or before the adapter caches the patterns (Python path); the external `PatternMatcher` owns its pattern and performs the recovery in its first `Initialize`. After recovery, structural validation and matching only read the pattern.
- **Pattern-side precomputation and backtracking copy exemption**: the matcher precomputes type decisions / input anchor sequences / Data flags for immutable pattern nodes (hot-path table lookup); pattern-side read-only indexes (output/capture tables) are built once per pattern per Run after type pre-pruning and shared within that pattern's matcher, and `MatchResult` backtracking snapshots copy only the matched-result containers.
- **Reusing mapped nodes for secondary output anchors of multi-output patterns**: when several output anchors of a pattern belong to the same node (e.g. LayerNorm `y`/`mean`/`variance`), `MatchRemainingOutputs` no longer re-enumerates candidates from the head of the candidate sequence for secondary output anchors; if the owning pattern node is already mapped, the mapped target node is tried as the only candidate (every other candidate necessarily fails the first anchor-pair consistency check, and the total cost grows quadratically with the number of candidates). A failed fast-path attempt returns immediately instead of falling back to full enumeration, avoiding repeated searches of the same subtree. Full enumeration is kept only for the defensive case where the mapped node has been removed from the target graph, preserving the original invalid-candidate semantics. Candidate enumeration drops from O(candidates²) back to O(candidates), and match results are identical to the fallback enumeration.
- **Doomed backtracking attempts no longer pay for a snapshot**: `MatchBranchByOutTensor` moves the read-only consistency check of the first anchor pair ahead of the `MatchResult` deep copy; a failing attempt returns with zero copies.
- **Boundary reuse**: the boundary validation artifact of a complete match (including the BFS-collected node set) is reused across matcher validation, pass marking and the replacement chain; the `IsSupportFuse` attribute check is performed once by the outer `CanFuse` (the fallback check for direct `SubgraphRewriter::Replace` calls is unchanged).
- **Cycle-detection BFS constant-factor optimization**: `WillCauseCycleIfFuse` now walks adjacency via the buffer overload of `Node::GetOutNodesPtr` into a caller-reused buffer, eliminating one temporary `vector` heap allocation per visited node; duplicate detection uses a contiguous, linear-probing epoch table that only bumps the epoch (no `clear`, no repeated rehash); the small matched set S uses linear vector search instead of constructing an `unordered_set` per call. Cycle-detection semantics and traversal domain are unchanged (single-node special case, data + control out-edges, skipping edges inside S, reaching S means a cycle).

### 2.4 Generate replacement graph with Replacement

`Replacement` returns another small graph used to replace the matched real subgraph.

If the pattern is `Add(x, 0)`, the replacement can just return input `x`:

```text
x ---- replacement output
```

If the pattern is `MatMul + Add`, the replacement can return `GEMM`:

```text
a ----\
b ----- GEMM ---- replacement output
c ----/
```

### 2.5 Replace and Reconnect

GE will delete the matched old subgraph, insert replacement, then reconnect external consumers to replacement according to pattern's declared input/output boundaries.

The most important here is "boundary". If boundaries are written incorrectly, even if pattern can match, it may not be able to safely replace.

**Contract: the `MeetRequirements` and `Replacement` callbacks must not modify the target graph** (adding/removing nodes or edges of the target graph, changing attributes of matched nodes, etc.; building and returning your own replacement graph is unrestricted). Boundary reuse and the removal of the redundant `IsSupportFuse` check outside `CanFuse` both rely on this; if callbacks modify the graph, a full-rescan path would mask it on the next rescan; the new framework collects candidates incrementally and no longer guarantees this. At DEBUG log level the framework runs a safety-net check after the callbacks (comparing the target graph node count and re-running the fusion attribute check on the boundary node set); it is zero-cost in release builds. Although `MatchResult` exposes no graph-mutating API, `GetMatchedNodes()` / `GetCapturedTensor()` yield real nodes and the type system does not forbid mutation, so this is a contractual rather than enforced constraint.

#### 2.5.1 Replacement performance mechanisms

The replacement chain (`SubgraphRewriter::Replace` → `ReplaceSubgraph`) has the following built-in performance mechanisms; the replacement result is unchanged (node set, edge set, attributes, `OpDesc` id sequence, relative node-table order, graph outputs, return values and logs all stay the same):

- **Batch pruning of fused nodes (single pass, stop once all are located)**: `PruneUnusedNodes` used to rescan the whole fused subgraph every round, read the data-edge count of each node from the graph, and call `RemoveNodeWithoutRelink` on a hit — which internally does an O(N) `find` over the node table from the beginning, i.e. |S| lookups for |S| nodes. Now the deletion set and deletion order are first computed in memory by replicating the same double loop (`CalcFusedNodePruneOrder`, replacing "read the data-edge count from the graph" with "read the in-memory edge count", never touching the graph), then handed to `GraphUtils::IsolateAndRemoveNodesWithoutRelink`, which traverses the node table once to cache an iterator per node to delete — **stopping at the rearmost node to delete** — so the traversal is bounded both by the full table and by the rearmost per-node `find` of the baseline, and when fused nodes are adjacent the remaining nodes are located in the same pass; afterwards the baseline's six steps "isolate / drop input-output node records / recursively remove subgraphs / erase from node table / clear owner graph / log" are replayed node by node in the same order. Out-data edges are counted per "anchor–peer anchor" edge instance, consistent with `Node::GetOutDataNodesSize`; duplicate edges and self-loops are registered by their actual count, and a self-loop node's out-degree never reaches zero so it never enters the deletion set. **The interleave of isolation and erasure is preserved**, so the id and node-table position of nodes added by the NoOp branch of `IsolateNode` are unchanged and no runtime guard is needed. The new interface does not change the existing semantics of `RemoveNodeWithoutRelink` (104 callers) or `RemoveNodesWithoutRelink`.
- **Cheaper membership test in execution-order inheritance**: the `node_filter` of `GraphUtils::InheritExecutionOrder` used to run `std::find` over `old_nodes` for every control edge, constructing a `shared_from_this()` temporary for each comparison. The membership test of `old_nodes` only answers "is it in the set" and takes part in no traversal or output order, so it is now a "raw-pointer sorted array + binary search". The index is built lazily on the first filter call — when `old_node` has no control neighbour the filter is never called and pure-data-edge graphs pay no index cost.
- Both lookup containers use "sorted array + binary search" rather than a hash container: lookup results are independent of platform and heap addresses (cross-platform consistency constraint), and for small |S| it saves an allocation and is cheaper to build than a hash container.
- **No NoOp nodes in execution-order inheritance when there is no cross-boundary control edge**: `GraphUtils::InheritExecutionOrder` used to always add a `NoOp` input node and a `NoOp` output node to the target graph regardless of control neighbours, then let `node_filter` decide which control edges are transferred to the NoOps, and finally delete the unused NoOps. On pure-data-edge graphs the two nodes are pure overhead (two `AddNode` + two `RemoveNode`, each an O(N) operation on the node table). Now, before adding NoOps, a read-only probe with the same predicate as `node_filter` scans the control-anchor peers of the fused nodes: if neither side has a control neighbour that "passes the filter", it returns success directly. The probe only looks at control anchors and returns on the first hit, strictly consistent with `NodeUtils::GetIn/OutControlNodes`; when either side has a cross-boundary control edge the original path is taken, the NoOp ids and node-table positions are unchanged, and the result is unchanged.
- **Attribute inheritance without a temporary node**: to obtain the 5 inherited attributes (user stream label, super kernel scope/options, AI/vector core num, deterministic, deterministic level), `InheritedOriginAttrAndOpName` used to create an empty `OpDesc`, call `FuseNodeKeepTopo` to actually insert the temporary node into the target graph, read the attributes back, and delete the node. These inheritance steps are pure computation — they only read attributes of the fused nodes and only write attributes of the fusion op, independent of the temporary node being in the graph — so the inheritance part of `FuseNodeKeepTopo` is extracted into `GraphUtils::InheritAttrsFromOriginNodes`, which computes directly into the `OpDesc`, and the replacement chain no longer inserts/deletes a temporary node. The `IsSupportFuse` check and the failure semantics are preserved unchanged (failure returns non-SUCCESS and the whole replacement fails).
- **Replacement-graph ownership transfer**: the replacement graph held by `RunPatternFusion` is a `GraphUniqPtr` just built by the `Replacement` callback and discarded after replacement, yet the replacement entry still ran `CopyComputeGraph` on it (a per-node protobuf serialization round trip). Now the internal entry `ReplaceSubgraphWithValidatedBoundary` and the public rvalue overload `SubgraphRewriter::Replace(SubgraphBoundary, Graph &&)` both take over the replacement graph: `GraphUtils::IsOpDescLosslessCloneable` first decides node by node whether "reuse the source node directly" and "use a `CopyOpDesc` clone" are equivalent (excluding what `CopyOpDesc` would drop: value-range/slice inference functions, tiling info, op library and engine names, subgraph instances, attributes without a serializer, required attrs, and the `expand_dims_rule` of TensorDescs); when every node is losslessly cloneable and the replacement graph has no subgraph, the source nodes are moved directly into the target graph, otherwise the whole thing falls back to a full copy. The lvalue overload keeps copying (the caller may continue to use its own graph after the call). **`Replacement` must return a new, exclusively owned graph on every call**, and the transfer carries one guard: every output of the replacement graph must be produced by a node inside the replacement graph: when the same replacement graph is passed in again (for example, the callback returns a shallow copy of a cached template), its non-IO nodes were already moved into the target graph by the previous replacement and the edges between them and the replacement NetOutput were removed, so the outputs have no producer and the framework fails before touching the target graph with an explicit reason (previously, a replacement graph with input nodes was only rejected incidentally by the subsequent topological-sort check as a possible cycle, which was hard to diagnose, and one without input nodes passed that check and crashed on a null pointer while relinking the boundary). This check applies to both the lvalue and rvalue entries.

## 3. Pattern Boundary Rules

Boundary rules are the most error-prone part when writing Pattern Pass. You can first remember one sentence:

**Pattern must completely explain where this subgraph receives external inputs, and which outputs still need to be passed to external use after replacement.**

### 3.1 Input Boundary

Any Tensor from outside the matching subgraph must be represented with input placeholder in pattern.

For example, to match `Add(x, 0)`, `x` comes from outside, constant `0` is created inside pattern:

```text
Data/Input ----\
                Add
Const(0) ------/
```

During matching, `Data/Input` can correspond to any upstream output in real graph.

### 3.2 Output Boundary

Any Tensor that will still be used by outside of subgraph after replacement must be pattern output.

For example, pattern is:

```text
X ---- A ---- out
```

If only `A`'s output is used by outside in real graph, then just declare `A` as pattern output.

If `X`'s output is also used by nodes outside pattern, must declare `X`'s output too:

```text
X ---- A ---- out0
|
out1
```

Otherwise after replacement, external nodes still want to use `X`'s output, but replacement doesn't provide output port for this Tensor, graph will disconnect. GE will try to reject such incomplete boundaries during matching phase.

### 3.3 Self-contained Constraint

For normal nodes inside pattern, if one of its outputs is not declared as pattern output, then all consumers of this output must also be inside pattern.

Can check with following questions:

- Will this Tensor still be used by external nodes after replacement?
- If yes, has it been declared as pattern output?
- If no, are its consumers all inside pattern?

### 3.4 Input Count Must Be Exact

Normal operator node's input count needs to match real graph. If an operator in real graph has 3 inputs, corresponding node in pattern must also have 3 inputs. Even if some inputs' sources are not cared about, still need to use input placeholders to fill.

### 3.5 Unsupported Pattern Contents

Pattern matching focuses on data topology, not suitable for expressing all graph structures. During development should avoid using in pattern:

| Content | Reason |
|---------|--------|
| Control edges | Pattern matcher doesn't match by control dependencies |
| Subgraphs | Doesn't support nested subgraph matching |
| Nodes with dynamic input count or dynamic output count | Cannot determine fixed input/output boundaries during matching |

### 3.6 Multi-output Pattern

A pattern can have multiple outputs. Multi-output is not "multiple patterns", but "one match exposes multiple output Tensors".

If just want to support multiple topologies, like simultaneously support `MatMul + Add` and `BatchMatMulV2 + Add`, should define multiple patterns.

## 4. Common Extension Points

### 4.1 CaptureTensor

Sometimes `MeetRequirements` or `Replacement` needs to read the real node corresponding to some intermediate Tensor in pattern, for example reading `MatMul`'s output description or attributes.

Then can capture this Tensor when defining pattern. After successful matching, retrieve it from `MatchResult` by capture order.

Python `@pattern` writing will automatically capture visited external inputs and `return`-ed pattern outputs; if want to read intermediate Tensors not returned as outputs, still need to use explicit composition and call `Pattern.capture_tensor`.

Typical uses:

- Check dtype, shape, format in `MeetRequirements`.
- Read original node attributes in `Replacement`, write to new node.
- Print hit location, convenient for confirming match results.

Reference samples:

- [C++ capture tensor sample](../../../../examples/fusion_pass/pattern_base_pass/2_fuse_matmul_add_pass_with_capture_tensor/cpp/README_en.md)
- [Python capture tensor sample](../../../../examples/fusion_pass/pattern_base_pass/2_fuse_matmul_add_pass_with_capture_tensor/python/README_en.md)

### 4.2 PatternMatcherConfig

By default, pattern mainly matches topology and operator types. Some scenarios want matcher to be stricter, for example:

- Const values in pattern must match Const values in real graph.
- IR attributes and values declared in pattern must match real graph.

Then can enable `PatternMatcherConfig`.

Common switches:

| Configuration | Effect |
|---------------|--------|
| `EnableConstValueMatch` / `enable_const_value_match` | Match Const values |
| `EnableIrAttrMatch` / `enable_ir_attr_match` | Match IR attributes and values |

If judgment logic is simple, strict and stable, can put into matcher configuration; if need tolerance, dtype normalization, multiple condition combinations, usually putting in `MeetRequirements` is clearer.

Reference samples:

- [C++ PatternMatcherConfig sample](../../../../examples/fusion_pass/pattern_base_pass/3_fuse_matmul_add_pass_with_pattern_matcher_config/cpp/README_en.md)
- [Python PatternMatcherConfig sample](../../../../examples/fusion_pass/pattern_base_pass/3_fuse_matmul_add_pass_with_pattern_matcher_config/python/README_en.md)

## 5. How to Understand DecomposePass

`DecomposePass` is a more special replacement: it doesn't need to first define a pattern graph, but directly declares "I want to handle which operator types".

For example, to split `Conv2D` with `groups > 1` into multiple normal `Conv2D`:

```text
Grouped Conv2D
      |
      v
Split(input) + Split(filter) + Conv2D * N + Concat
```

Execution flow is:

```text
Find nodes by op type -> MeetRequirements judge if this node needs split -> Replacement generate replacement subgraph
```

`DecomposePass` suits:

- Target is single operator.
- Whether to replace mainly determined by this operator's attributes.
- Replacement will expand this operator into multiple operators.

Reference samples:

- [C++ DecomposePass sample](../../../../examples/fusion_pass/pattern_base_pass/6_decompose_grouped_conv_to_splited_pass/cpp/README_en.md)
- [Python DecomposePass sample](../../../../examples/fusion_pass/pattern_base_pass/6_decompose_grouped_conv_to_splited_pass/python/README_en.md)

## 6. V2 Version and CustomPassContext

### 6.1 V2 Version: PatternFusionPassV2 and DecomposePassV2

The `PatternFusionPass` and `DecomposePass` introduced above are the V1 versions (@since 8.5.0). GE also provides V2 versions: `PatternFusionPassV2` (`pattern_fusion_pass.h`, @since 9.1.0/2026-05) and `DecomposePassV2` (`decompose_pass.h`, @since 9.1.0/2026-05).

The difference between V2 and V1 is: V2 additionally passes a `CustomPassContext &pass_context` parameter to the `MeetRequirements` and `Replacement` hooks, enabling subclasses to read configuration options (via `GetOptionValue`) or write error messages (via `SetErrorMessage`) within hooks before making decisions.

V1 and V2 share the same registration macros (`REG_FUSION_PASS` / `REG_DECOMPOSE_PASS`), and the matching/replacement main loop also shares the same implementation (`pattern_fusion_run.h`, `decompose_pass_run.h`). The factory is version-agnostic.

When a pass needs to read configuration options or write error messages within hooks, the V2 version should be used; otherwise V1 is sufficient.

### 6.2 CustomPassContext

`CustomPassContext` (`register_custom_pass.h`) is the context object for all fusion passes, providing the following capabilities:

| Method | Effect | Since Version |
|--------|--------|---------------|
| `SetErrorMessage` / `GetErrorMessage` | Write/read error messages during pass execution | 8.5.0 |
| `GetOptionValue` | Get configuration value from context by option key | 9.0.0 |
| `SetPassName` / `GetPassName` | Set/get pass name | 9.0.0 |

In V1, `CustomPassContext` is only passed as a parameter to the `Run` method, and subclasses cannot directly access it in the `MeetRequirements`/`Replacement` hooks. In V2, `pass_context` is further passed through to these two hooks, so subclasses can directly use the above capabilities within hooks.

## 7. Pass Execution Stage

Pass needs to specify execution stage when registering. Stage determines what graph state pass can see, also determines whether replacement needs to do shape derivation itself.

Registration examples:

```cpp
// PatternFusionPass
REG_FUSION_PASS(ClassName).Stage(CustomPassStage::kBeforeInferShape);

// DecomposePass
REG_DECOMPOSE_PASS(ClassName, {"Conv2D"}).Stage(CustomPassStage::kBeforeInferShape);
```

```python
@register_fusion_pass(name="MyFusionPass", stage=PassStage.BEFORE_INFER_SHAPE)
@register_decompose_pass(name="MyDecomposePass", stage=PassStage.BEFORE_INFER_SHAPE, op_types=["Conv2D"])
```

| Mechanism Stage | Python Enum | C++ Enum | Usage Recommendation |
|----------------|-------------|----------|----------------------|
| Before InferShape | `PassStage.BEFORE_INFER_SHAPE` | `CustomPassStage::kBeforeInferShape` | Most commonly used. Replacement will enter unified shape derivation flow afterwards |
| After InferShape | `PassStage.AFTER_INFER_SHAPE` | `CustomPassStage::kAfterInferShape` | Replacement needs to ensure output shape etc. info correct itself |
| After builtin fusion | `PassStage.AFTER_BUILTIN_FUSION_PASS` | `CustomPassStage::kAfterBuiltinFusionPass` | Use when want to handle after GE builtin fusion completes |
| After original graph optimization | `PassStage.AFTER_ORIGIN_GRAPH_OPTIMIZE` | `CustomPassStage::kAfterOriginGraphOptimize` | Use when want to append custom handling after original graph optimization ends |

Note: The C++ enum also includes the `kAfterAssignLogicStream` stage (@since 8.5.0), but this stage only supports stream allocation passes (`CustomAllocateStreamPassFunc`) and cannot be used for PatternFusionPass/DecomposePass. If a pass is mistakenly registered to this stage, it will be ignored.

Initial development suggests first choosing before InferShape stage. Only consider after InferShape stage when your judgment must depend on already derived shapes, or replacement itself will explicitly call shape derivation.

For passes registered at after InferShape and later stages, as mentioned above "replacement needs to ensure output shape etc. info correct itself". For this purpose GE provides the `InferShapeUtil` utility class (`infer_shape_util.h`, @since 9.1.0/2026-06), providing three `InferShape` overloads:

| Overload Parameter | Applicable Scenario |
|--------------------|---------------------|
| `SubgraphBoundary` | General scenario |
| `MatchResult` | PatternFusionPass convenience overload |
| `GNode` | DecomposePass convenience overload |

This utility will synchronize the shape/dtype/format from the original graph inputs to the corresponding Data nodes in the replacement graph based on subgraph boundaries, and perform full graph derivation. Just call it in `Replacement` after building the replacement graph, no need to derive node by node yourself.

On the Python side, the same capability can be called via `ge.passes.infer_shape` ([API doc](../../../en/api/graph_engine_api/python/ge/passes/infer_shape.md)), with the `source` parameter accepting `MatchResult`, `Node`, or `SubgraphBoundary` respectively; on call failure, must not proceed with replacement.

## 8. Pass Default Switch State (PassSwitch)

### 8.1 Why Default Switch Is Needed

GE sets a thread-local built-in origin while loading `opgraph` and `ophost` libraries declared in the OPP deliverables manifest. The GE fusion pass registry records the origin at registration time. Vendor libraries, custom pass plugins, and registrations without a built-in marker retain the custom pass switch rules. The legacy OPP discovery path does not mark passes as built-in. The origin does not depend on the library path, registration macro, or execution stage, and does not affect FE registration or scheduling.

`FusionPassExecutor` uses the following priority for built-in fusion passes:

| Priority | Source | Description |
|----------|--------|-------------|
| 1 (highest) | graph option | `PassName:on/off` in `ge.optimizationSwitch`, takes effect at runtime |
| 2 | Optimization level | Built-in GE fusion passes are registered at O3 by default and skipped at O1 unless explicitly enabled by name in `ge.optimizationSwitch` |
| 3 | JSON exact match | `"on"` or `"off"` for this pass name in `fusion_switch_file` |
| 4 | JSON ALL wildcard | `"on"` or `"off"` for `"ALL"` in `fusion_switch_file`, used only if there is no exact match |
| 5 (lowest) | Registration default | `PassSwitch` declared at pass registration time, defaults to `kOn` if not declared |

Custom `REG_FUSION_PASS` and `REGISTER_CUSTOM_PASS` passes are not built-in GE fusion passes and are not controlled by the optimization-level layer; they continue to follow runtime switches and the registration default.

The registration default was a fixed `return true` before 9.3.0(2026-09), meaning all passes execute by default. This forced passes with precision risk or performance regression to only be guarded via conditional judgment in `MeetRequirements`, which is not intuitive and cannot skip pass instance creation at initialization phase.

The `PassSwitch` enum (`register_custom_pass.h`, @since 9.3.0/2026-09) defines the registration default state:

| Enum Value | Semantics |
|------------|-----------|
| `PassSwitch::kOn` | Pass enabled by default (consistent with historical behavior). Default value when switch parameter is not provided |
| `PassSwitch::kOff` | Pass disabled by default. Only executes when user explicitly enables it via JSON or graph option |

### 8.2 Declaring Default Switch at Registration

All three registration macros keep their original signatures. Default switch state is declared via chained `DefaultSwitch(PassSwitch)` call. When `DefaultSwitch` is not called, impl constructor defaults to `kOn`, consistent with historical behavior:

```cpp
// PatternFusionPass
REG_FUSION_PASS(MyPass).Stage(CustomPassStage::kBeforeInferShape);                              // default kOn, compatible
REG_FUSION_PASS(RiskyPass).DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kAfterInferShape); // default kOff

// DecomposePass
REG_DECOMPOSE_PASS(MyDecomposePass, {"Conv2D"}).Stage(CustomPassStage::kBeforeInferShape);                              // default kOn, compatible
REG_DECOMPOSE_PASS(RiskyDecomposePass, {"Conv2D"}).DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kBeforeInferShape); // default kOff

// Custom Pass (REGISTER_CUSTOM_PASS)
REGISTER_CUSTOM_PASS("MyCustomPass").Stage(CustomPassStage::kBeforeInferShape);                              // default kOn, compatible
REGISTER_CUSTOM_PASS("RiskyCustomPass").DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kBeforeInferShape); // default kOff
```

Both registration data classes (`FusionPassRegistrationData`, `PassRegistrationData`) add a `DefaultSwitch(PassSwitch)` chain method and a `GetDefaultSwitch()` getter. The `ToString()` output also includes switch info, e.g. `"Pass Name[MyPass], stage[BeforeInferShape], switch[off]"`.

### 8.3 Runtime Configuration Overrides Registration Default

For custom passes, `PassOptionUtils::IsPassEnable` checks the explicit `on/off` override, the switch file, and the registration default, in that order. `FusionPassExecutor` handles built-in fusion passes separately: if there is no explicit override, it checks the optimization level before consulting the switch file or the registration default.

The following table applies to custom passes and to built-in fusion passes that are allowed at the selected optimization level:

| Registration Default | Runtime Config | Result |
|----------------------|----------------|--------|
| kOff | No config | Skipped (pass disabled by default) |
| kOff | JSON exact "on" | Executed (config overrides registration default) |
| kOff | JSON "ALL":"on" | Executed (ALL wildcard overrides registration default) |
| kOff | graph option "on" | Executed (option overrides registration default) |
| kOn (default) | No config | Executed (consistent with historical behavior) |
| kOn (default) | JSON pass "off" | Skipped (consistent with historical behavior) |

### 8.4 Compatibility Notes

Registration code that does not call `DefaultSwitch()` has impl constructor initialize `default_switch_` to `kOn`. This ensures:

- Existing operator repository code compiles with new headers without modification (source compatible)
- `.so` compiled without calling `DefaultSwitch` loads unaffected on old GE runtime (ABI/runtime compatible)

Chained call to `DefaultSwitch(pass_switch)` references the method symbol, which does not exist in GE runtime before 9.3.0. If the operator repository needs to run on old GE, use `COMPILER_VERSION_NUM` compile macro guard:

```cpp
#if COMPILER_VERSION_NUM >= 9030000
REG_FUSION_PASS(MyPass).DefaultSwitch(PassSwitch::kOff).Stage(CustomPassStage::kBeforeInferShape);
#else
REG_FUSION_PASS(MyPass).Stage(CustomPassStage::kBeforeInferShape);
#endif
```

## 9. Python and C++ Relationship

Both Python and C++ passes will connect to GE's unified pass scheduling flow.

Main differences are in development experience and delivery method:

| Dimension | Python | C++ |
|-----------|--------|-----|
| Integration method | Load `.py` files or directories at runtime through `ASCEND_GE_PY_PASS_PATH` | Compile into `.so` then loaded by GE |
| Pattern writing | Recommend `@pattern` expression writing, also compatible with explicit composition | Use `EsGraphBuilder` explicit composition |
| Replacement writing | Can return expression, e.g. `return inputs[0]` | Return `GraphUniqPtr` |
| Suitable scenarios | Rapid development, business-side on-demand integration | Productized delivery, reuse C++ code, need stronger compile-time control |

If just adding one rule and verifying effect, suggest first write in Python. After rule stabilizes, if have delivery form or performance requirements, then consider C++ implementation.

When a Python Pass is delivered as a single `.py` file, the loader temporarily adds its parent directory for explicit sibling imports and restores `sys.path` after successful or failed loading. Modules imported during plugin loading stay in `sys.modules` per Python rules, so same-named dependencies across different plugin directories are not isolated.

## 10. Pre-development Checklist

Answer these questions before writing pass:

- Is what to handle "a subgraph segment" or "single operator"?
- If subgraph segment, are all external inputs of pattern declared?
- Are all outputs still used by outside after replacement declared?
- Is topology matching sufficient, or need to check dtype, shape, attributes or Const values in `MeetRequirements`?
- Is replacement input order consistent with pattern boundaries?
- Is registration stage appropriate? If running after InferShape, has replacement handled shape derivation?
- Does the pass have precision risk or performance regression? Should it declare `PassSwitch::kOff` to disable by default?
- Can use `DUMP_GE_GRAPH=1` to compare graph before and after replacement, confirm rule actually took effect?
