#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ----------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software; you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------

"""DAG critical path, parallelism upper bound, and profile-aligned metrics."""

from __future__ import annotations

from collections import defaultdict, deque
from dataclasses import dataclass, field
from typing import Dict, List, Optional, Sequence, Set, Tuple

from ..parsers.ge_proto_parser import GeGraph, GeNode
from ..parsers.profiling_parser import OpProfileSummary, ProfilingDataset
from ..parsers.soc_detector import SocSpec

# Non-compute structural nodes excluded from active compute metrics unless profiled.
_STRUCTURAL_OP_TYPES = frozenset(
    {
        "Data",
        "Const",
        "Constant",
        "NetOutput",
        "Variable",
        "VariableV2",
        "Placeholder",
        "NoOp",
        "RefData",
        "FileConstant",
        "FrameworkOp",
    }
)


@dataclass
class EnrichedNode:
    node: GeNode
    duration_us: float
    is_active: bool
    profile: Optional[OpProfileSummary]
    effective_core_type: str  # AIC | AIV | MIX_AIC | MIX_AIV | HCCL | AICPU | UNKNOWN
    cube_block_num: int
    vec_block_num: int
    max_mte2_ratio: float
    is_skipped_by_minidag: bool
    skip_reason: str = ""
    working_set_bytes: int = 0
    max_compute_ratio: float = 0.0


_DTYPE_BYTES: Dict[str, int] = {
    "DT_FLOAT": 4,
    "DT_FLOAT32": 4,
    "DT_INT32": 4,
    "DT_UINT32": 4,
    "DT_FLOAT16": 2,
    "DT_BF16": 2,
    "DT_BFLOAT16": 2,
    "DT_INT16": 2,
    "DT_UINT16": 2,
    "DT_INT8": 1,
    "DT_UINT8": 1,
    "DT_BOOL": 1,
    "DT_DOUBLE": 8,
    "DT_INT64": 8,
    "DT_UINT64": 8,
}


def _estimate_node_working_set_bytes(node: GeNode) -> int:
    """Estimate total input + output tensor footprint in bytes from GE tensor descs."""
    total = 0
    for desc in (*node.input_descs, *node.output_descs):
        if desc.size and desc.size > 0:
            total += int(desc.size)
            continue
        if not desc.shape or any(d <= 0 for d in desc.shape):
            continue
        elems = 1
        for d in desc.shape:
            elems *= int(d)
        bpe = _DTYPE_BYTES.get((desc.dtype or "").upper(), 2)
        total += elems * bpe
    return total


@dataclass
class DagMetrics:
    graph_name: str
    total_nodes: int
    active_compute_nodes: int
    matched_profile_nodes: int
    profile_match_ratio: float
    data_edge_count: int
    control_edge_count: int
    serial_duration_us: float
    critical_path_us: float
    critical_path_nodes: List[str]
    theoretical_speedup: float
    data_only_critical_path_us: float
    data_only_theoretical_speedup: float
    control_edge_speedup_loss: float
    min_path_cover_width: int
    stream_label_groups: Dict[str, int]
    stream_label_duration_ratio: float
    skipped_special_nodes: int
    skipped_special_duration_ratio: float
    aic_duration_us: float
    aiv_duration_us: float
    mix_duration_us: float
    hccl_duration_us: float
    other_duration_us: float
    avg_cube_core_util: float
    avg_vec_core_util: float
    high_mte2_duration_ratio: float
    tiny_op_count: int
    tiny_op_ratio: float
    tiny_op_duration_ratio: float
    enriched_nodes: Dict[str, EnrichedNode] = field(default_factory=dict)
    pure_memory_bound_duration_ratio: float = 0.0
    dual_saturated_duration_ratio: float = 0.0

    def to_summary_dict(self) -> Dict[str, object]:
        return {
            "graph_name": self.graph_name,
            "total_nodes": self.total_nodes,
            "active_compute_nodes": self.active_compute_nodes,
            "matched_profile_nodes": self.matched_profile_nodes,
            "profile_match_ratio": round(self.profile_match_ratio, 4),
            "data_edge_count": self.data_edge_count,
            "control_edge_count": self.control_edge_count,
            "serial_duration_us": round(self.serial_duration_us, 2),
            "critical_path_us": round(self.critical_path_us, 2),
            "theoretical_speedup": round(self.theoretical_speedup, 4),
            "data_only_critical_path_us": round(self.data_only_critical_path_us, 2),
            "data_only_theoretical_speedup": round(
                self.data_only_theoretical_speedup, 4
            ),
            "control_edge_speedup_loss": round(self.control_edge_speedup_loss, 4),
            "min_path_cover_width": self.min_path_cover_width,
            "stream_label_groups": self.stream_label_groups,
            "stream_label_duration_ratio": round(self.stream_label_duration_ratio, 4),
            "skipped_special_nodes": self.skipped_special_nodes,
            "skipped_special_duration_ratio": round(
                self.skipped_special_duration_ratio, 4
            ),
            "core_duration_breakdown_us": {
                "AIC": round(self.aic_duration_us, 2),
                "AIV": round(self.aiv_duration_us, 2),
                "MIX": round(self.mix_duration_us, 2),
                "HCCL": round(self.hccl_duration_us, 2),
                "OTHER": round(self.other_duration_us, 2),
            },
            "avg_cube_core_util": round(self.avg_cube_core_util, 4),
            "avg_vec_core_util": round(self.avg_vec_core_util, 4),
            "high_mte2_duration_ratio": round(self.high_mte2_duration_ratio, 4),
            "pure_memory_bound_duration_ratio": round(
                self.pure_memory_bound_duration_ratio, 4
            ),
            "dual_saturated_duration_ratio": round(
                self.dual_saturated_duration_ratio, 4
            ),
            "tiny_op_count": self.tiny_op_count,
            "tiny_op_ratio": round(self.tiny_op_ratio, 4),
            "tiny_op_duration_ratio": round(self.tiny_op_duration_ratio, 4),
            "critical_path_top_nodes": self.critical_path_nodes[:15],
        }


def _infer_effective_core_type(
    node: GeNode, profile: Optional[OpProfileSummary]
) -> str:
    if profile is not None:
        tt = profile.task_type
        if tt == "AI_CORE":
            return "AIC"
        if tt == "AI_VECTOR_CORE":
            return "AIV"
        if tt in {"MIX_AIC", "MIX_AIV", "HCCL"}:
            return tt
        if tt == "AI_CPU":
            return "AICPU"
    ct = node.core_type
    if ct != "UNKNOWN":
        return ct
    op_lower = node.op_type.lower()
    if any(
        tok in op_lower
        for tok in (
            "allreduce",
            "allgather",
            "reducescatter",
            "alltoall",
            "hccl",
            "broadcast",
        )
    ):
        if op_lower != "broadcastto":
            return "HCCL"
    if any(
        tok in op_lower
        for tok in (
            "matmul",
            "conv2d",
            "conv3d",
            "batchmatmul",
            "gemm",
            "flashattention",
        )
    ):
        return "AIC"
    return "UNKNOWN"


def _topological_order(
    nodes: Sequence[str], edges: Sequence[Tuple[str, str]]
) -> List[str]:
    indeg: Dict[str, int] = {n: 0 for n in nodes}
    succs: Dict[str, List[str]] = defaultdict(list)
    for u, v in edges:
        if u == v or u not in indeg or v not in indeg:
            continue
        succs[u].append(v)
        indeg[v] += 1
    queue = deque(n for n in nodes if indeg[n] == 0)
    order: List[str] = []
    while queue:
        u = queue.popleft()
        order.append(u)
        for v in succs[u]:
            indeg[v] -= 1
            if indeg[v] == 0:
                queue.append(v)
    if len(order) < len(nodes):
        # Fallback: append any remaining nodes in original order if cyclic
        seen = set(order)
        order.extend(n for n in nodes if n not in seen)
    return order


def _compute_critical_path(
    nodes: Sequence[str],
    edges: Sequence[Tuple[str, str]],
    weights: Dict[str, float],
) -> Tuple[float, List[str]]:
    order = _topological_order(nodes, edges)
    preds: Dict[str, List[str]] = defaultdict(list)
    node_set = set(nodes)
    for u, v in edges:
        if u != v and u in node_set and v in node_set:
            preds[v].append(u)

    dp: Dict[str, float] = {}
    parent: Dict[str, Optional[str]] = {}
    best_end: Optional[str] = None
    best_val = -1.0

    for n in order:
        w = weights.get(n, 0.0)
        best_p: Optional[str] = None
        best_prev = 0.0
        for p in preds.get(n, ()):
            val = dp.get(p, 0.0)
            if val > best_prev:
                best_prev = val
                best_p = p
        dp[n] = best_prev + w
        parent[n] = best_p
        if dp[n] > best_val:
            best_val = dp[n]
            best_end = n

    path: List[str] = []
    cur = best_end
    visited: Set[str] = set()
    while cur is not None and cur not in visited:
        visited.add(cur)
        if weights.get(cur, 0.0) > 0.0:
            path.append(cur)
        cur = parent.get(cur)
    path.reverse()
    return max(0.0, best_val), path


def _compute_min_path_cover_width(
    active_nodes: Sequence[str],
    edges: Sequence[Tuple[str, str]],
) -> int:
    """Compute minimum path cover size of the active DAG via Hopcroft-Karp bipartite matching.

    In a DAG with ``N`` nodes and maximum matching ``M`` on the split bipartite
    graph ``(u_out -> v_in)``, the minimum path cover size is ``N - M``.
    """
    n = len(active_nodes)
    if n <= 1:
        return n
    if n > 2000:
        # Fast width estimate via max antichain level width for huge graphs
        order = _topological_order(active_nodes, edges)
        active_set = set(active_nodes)
        preds: Dict[str, List[str]] = defaultdict(list)
        for u, v in edges:
            if u != v and u in active_set and v in active_set:
                preds[v].append(u)
        level: Dict[str, int] = {}
        by_level: Dict[int, int] = defaultdict(int)
        for node in order:
            lv = 0
            for p in preds.get(node, ()):
                lv = max(lv, level.get(p, 0) + 1)
            level[node] = lv
            by_level[lv] += 1
        return min(64, max(by_level.values(), default=1))

    idx_of = {name: idx for idx, name in enumerate(active_nodes)}
    adj: List[List[int]] = [[] for _ in range(n)]
    seen_e: Set[Tuple[int, int]] = set()
    for u, v in edges:
        iu = idx_of.get(u)
        iv = idx_of.get(v)
        if iu is None or iv is None or iu == iv:
            continue
        if (iu, iv) not in seen_e:
            seen_e.add((iu, iv))
            adj[iu].append(iv)

    pair_u = [-1] * n
    pair_v = [-1] * n
    dist = [0] * n
    inf = 10**9

    def bfs() -> bool:
        q: deque[int] = deque()
        found = False
        for u in range(n):
            if pair_u[u] == -1:
                dist[u] = 0
                q.append(u)
            else:
                dist[u] = inf
        while q:
            u = q.popleft()
            for v in adj[u]:
                pu = pair_v[v]
                if pu == -1:
                    found = True
                elif dist[pu] == inf:
                    dist[pu] = dist[u] + 1
                    q.append(pu)
        return found

    def dfs(u: int) -> bool:
        for v in adj[u]:
            pu = pair_v[v]
            if pu == -1 or (dist[pu] == dist[u] + 1 and dfs(pu)):
                pair_u[u] = v
                pair_v[v] = u
                return True
        dist[u] = inf
        return False

    matching = 0
    while bfs():
        for u in range(n):
            if pair_u[u] == -1 and dfs(u):
                matching += 1
    return max(1, n - matching)


def ge_cv_side(node: GeNode) -> str:
    """Return GE native CV stream eligibility strictly from compile attributes.

    Mirrors ``StreamUtils::IsAivNode`` / ``StreamUtils::IsAicNode`` in
    ``compiler/graph/build/stream/stream_utils.cc``: requires
    ``_cube_vector_core_type`` to be present on the compiled node.
    """
    raw = node.attrs.get("_cube_vector_core_type")
    if not isinstance(raw, str) or not raw.strip():
        return "NONE"
    ct = raw.strip().upper()
    if ct in {"AIV", "MIX_AIV"}:
        return "AIV"
    if ct == "MIX":
        return "AIV" if node.attrs.get("_mix_is_aiv") is True else "AIC"
    return "AIC"


def compute_dag_metrics(
    graph: GeGraph,
    profiling: Optional[ProfilingDataset],
    soc: SocSpec,
    *,
    default_unmatched_duration_us: float = 10.0,
) -> DagMetrics:
    """Attach profiling metrics onto a GE graph and compute structural bounds."""
    scoped_prof = (
        profiling.select_for_node_names([node.name for node in graph.nodes])
        if profiling is not None
        else None
    )
    enriched: Dict[str, EnrichedNode] = {}
    matched_count = 0
    active_count = 0

    for node in graph.nodes:
        prof = scoped_prof.match(node.name) if scoped_prof is not None else None
        is_structural = node.op_type in _STRUCTURAL_OP_TYPES
        skip_reason = ""
        if node.op_type == "NetOutput":
            skip_reason = "NetOutput"
        elif node.is_rts_label:
            skip_reason = "rts_label"
        elif node.has_subgraphs:
            skip_reason = "subgraph_call"
        elif node.stream_id == -1:
            skip_reason = "invalid_origin_stream"

        is_active = (not is_structural) or (prof is not None)
        if prof is not None:
            matched_count += 1
            dur = prof.median_duration_us
            cube_blk = prof.cube_block_num
            vec_blk = prof.vec_block_num
            mte2 = prof.max_mte2_ratio
            comp = prof.max_compute_ratio
        else:
            dur = 0.0 if is_structural else default_unmatched_duration_us
            cube_blk = 0
            vec_blk = 0
            mte2 = 0.0
            comp = 0.0

        if is_active:
            active_count += 1

        enriched[node.name] = EnrichedNode(
            node=node,
            duration_us=dur,
            is_active=is_active,
            profile=prof,
            effective_core_type=_infer_effective_core_type(node, prof),
            cube_block_num=cube_blk,
            vec_block_num=vec_blk,
            max_mte2_ratio=mte2,
            is_skipped_by_minidag=bool(skip_reason),
            skip_reason=skip_reason,
            working_set_bytes=_estimate_node_working_set_bytes(node),
            max_compute_ratio=comp,
        )

    all_node_names = [n.name for n in graph.nodes]
    all_edges = [(e.src, e.dst) for e in graph.edges]
    data_only_edges = [(e.src, e.dst) for e in graph.edges if not e.is_control]
    weights = {name: item.duration_us for name, item in enriched.items()}

    serial_us = sum(weights.values())
    cp_us, cp_nodes = _compute_critical_path(all_node_names, all_edges, weights)
    data_cp_us, _ = _compute_critical_path(all_node_names, data_only_edges, weights)

    theo_speedup = (serial_us / cp_us) if cp_us > 0 else 1.0
    data_theo_speedup = (serial_us / data_cp_us) if data_cp_us > 0 else 1.0
    ctrl_loss = max(0.0, data_theo_speedup - theo_speedup)

    active_names = [
        n.name
        for n in graph.nodes
        if enriched[n.name].is_active and enriched[n.name].duration_us > 0
    ]
    # Build transitive-collapsed edges across inactive structural nodes for width calc
    active_set = set(active_names)
    succ_map: Dict[str, List[str]] = defaultdict(list)
    for u, v in all_edges:
        succ_map[u].append(v)

    collapsed_edges: List[Tuple[str, str]] = []
    for u in active_names:
        # BFS through inactive nodes only
        q = deque(succ_map.get(u, ()))
        seen: Set[str] = set()
        while q:
            cur = q.popleft()
            if cur in seen:
                continue
            seen.add(cur)
            if cur in active_set:
                collapsed_edges.append((u, cur))
            else:
                for nxt in succ_map.get(cur, ()):
                    if nxt not in seen:
                        q.append(nxt)

    width = _compute_min_path_cover_width(active_names, collapsed_edges)

    # Breakdowns
    stream_label_groups: Dict[str, int] = defaultdict(int)
    stream_label_dur = 0.0
    skipped_nodes = 0
    skipped_dur = 0.0
    aic_us = aiv_us = mix_us = hccl_us = other_us = 0.0
    cube_utils: List[Tuple[float, float]] = []
    vec_utils: List[Tuple[float, float]] = []
    high_mte2_dur = 0.0
    pure_mem_dur = 0.0
    dual_sat_dur = 0.0
    tiny_count = 0
    tiny_dur = 0.0

    for item in enriched.values():
        if not item.is_active:
            continue
        dur = item.duration_us
        lbl = item.node.stream_label
        if lbl:
            stream_label_groups[lbl] += 1
            stream_label_dur += dur
        if item.is_skipped_by_minidag:
            skipped_nodes += 1
            skipped_dur += dur

        ct = item.effective_core_type
        if ct == "AIC":
            aic_us += dur
        elif ct == "AIV":
            aiv_us += dur
        elif ct in {"MIX_AIC", "MIX_AIV"}:
            mix_us += dur
        elif ct == "HCCL":
            hccl_us += dur
        else:
            other_us += dur

        if item.cube_block_num > 0 and soc.ai_core_cnt > 0:
            cube_utils.append((min(1.0, item.cube_block_num / soc.ai_core_cnt), dur))
        if item.vec_block_num > 0 and soc.vector_core_cnt > 0:
            vec_utils.append((min(1.0, item.vec_block_num / soc.vector_core_cnt), dur))
        if item.max_mte2_ratio >= 0.5:
            high_mte2_dur += dur
            if (
                item.max_compute_ratio >= 0.5
                and (item.max_mte2_ratio - item.max_compute_ratio) < 0.15
            ):
                dual_sat_dur += dur
            else:
                pure_mem_dur += dur
        if 0.0 < dur < 10.0:
            tiny_count += 1
            tiny_dur += dur

    def _weighted_avg(pairs: Sequence[Tuple[float, float]]) -> float:
        total_w = sum(w for _, w in pairs)
        if total_w <= 0:
            return 0.0
        return sum(val * w for val, w in pairs) / total_w

    return DagMetrics(
        graph_name=graph.name,
        total_nodes=len(graph.nodes),
        active_compute_nodes=active_count,
        matched_profile_nodes=matched_count,
        profile_match_ratio=(matched_count / active_count) if active_count > 0 else 0.0,
        data_edge_count=len(graph.data_edges),
        control_edge_count=len(graph.control_edges),
        serial_duration_us=serial_us,
        critical_path_us=cp_us,
        critical_path_nodes=cp_nodes,
        theoretical_speedup=theo_speedup,
        data_only_critical_path_us=data_cp_us,
        data_only_theoretical_speedup=data_theo_speedup,
        control_edge_speedup_loss=ctrl_loss,
        min_path_cover_width=width,
        stream_label_groups=dict(stream_label_groups),
        stream_label_duration_ratio=(stream_label_dur / serial_us)
        if serial_us > 0
        else 0.0,
        skipped_special_nodes=skipped_nodes,
        skipped_special_duration_ratio=(skipped_dur / serial_us)
        if serial_us > 0
        else 0.0,
        aic_duration_us=aic_us,
        aiv_duration_us=aiv_us,
        mix_duration_us=mix_us,
        hccl_duration_us=hccl_us,
        other_duration_us=other_us,
        avg_cube_core_util=_weighted_avg(cube_utils),
        avg_vec_core_util=_weighted_avg(vec_utils),
        high_mte2_duration_ratio=(high_mte2_dur / serial_us) if serial_us > 0 else 0.0,
        tiny_op_count=tiny_count,
        tiny_op_ratio=(tiny_count / active_count) if active_count > 0 else 0.0,
        tiny_op_duration_ratio=(tiny_dur / serial_us) if serial_us > 0 else 0.0,
        enriched_nodes=enriched,
        pure_memory_bound_duration_ratio=(
            (pure_mem_dur / serial_us) if serial_us > 0 else 0.0
        ),
        dual_saturated_duration_ratio=(
            (dual_sat_dur / serial_us) if serial_us > 0 else 0.0
        ),
    )
