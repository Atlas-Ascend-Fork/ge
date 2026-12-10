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

"""Offline multi-stream planner & resource-aware discrete-event simulator.

Reuses ``graph-autofusion/multistream`` directly for ``LoadBalance:N``,
``MainStream:N``, and profiling-weighted ``LoadBalance:N+prof`` modes, and
faithfully replicates GE's ``MarkCvParallelAivNodes`` for ``cv`` mode.
"""

from __future__ import annotations

import ctypes
import os
import statistics
import sys
from collections import defaultdict, deque
from contextlib import contextmanager
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, Iterator, List, Optional, Sequence, Set, Tuple

from ..parsers.ge_proto_parser import GeGraph
from ..parsers.soc_detector import SocSpec
from .dag_metrics import DagMetrics, EnrichedNode, ge_cv_side

DEFAULT_EVENT_SYNC_US = 1.5
DEFAULT_FIXED_STEP_OVERHEAD_US = 24.0
DEFAULT_STREAM_LAUNCH_US = 3.0
DEFAULT_KERNEL_TAIL_US = 0.0
DEFAULT_KERNEL_TAIL_MAX_FRAC = 0.0
DEFAULT_BW_CONTENTION_BETA = 1.00
DEFAULT_MTE2_BW_THRESHOLD = 0.60
DEFAULT_CORE_CONTENTION_EXP = 1.00


def _candidate_multistream_roots() -> List[Path]:
    roots: List[Path] = []
    env_path = os.environ.get("MULTISTREAM_PKG_PATH", "").strip()
    if env_path:
        roots.append(Path(env_path))
    # Auto-discover CANN bundled `python/site-packages/multistream`
    for env_key in ("ASCEND_HOME_PATH", "ASCEND_TOOLKIT_HOME", "ASCEND_AICPU_PATH"):
        val = os.environ.get(env_key, "").strip()
        if val:
            roots.append(Path(val) / "python" / "site-packages")
    opp_path = os.environ.get("ASCEND_OPP_PATH", "").strip()
    if opp_path:
        roots.append(Path(opp_path).parent / "python" / "site-packages")
    roots.append(Path("/usr/local/Ascend/ascend-toolkit/latest/python/site-packages"))
    # Support sibling checkout `<workspace>/graph-autofusion` alongside `<workspace>/ge`
    try:
        ge_root = Path(__file__).resolve().parents[4]
        roots.append(ge_root.parent / "graph-autofusion")
    except IndexError:
        pass
    return roots


@dataclass(frozen=True)
class CandidateConfig:
    """Canonical representation of one GE native auto-multistream configuration."""

    label: str  # e.g., "default", "cv", "LoadBalance:4", "LoadBalance:4+prof"
    ge_mode: str  # value passed to ge.autoMultistreamParallelMode
    strategy: str  # "default" | "cv" | "LoadBalance" | "MainStream"
    max_streams: int  # 1 for default, 2 for cv, N for DAG modes
    use_profiling: bool = False
    source: str = "auto"  # "baseline" | "auto" | "user_extra"

    def to_dict(self) -> Dict[str, object]:
        return {
            "label": self.label,
            "ge_mode": self.ge_mode,
            "strategy": self.strategy,
            "max_streams": self.max_streams,
            "use_profiling": self.use_profiling,
            "source": self.source,
        }


@dataclass
class SimulationResult:
    config: CandidateConfig
    required_streams: int
    predicted_makespan_us: float
    predicted_speedup: float
    cross_stream_events: int
    event_overhead_us: float
    sim_overlap_pct: float
    peak_aic_blocks: int
    peak_aiv_blocks: int
    core_wait_us: float
    bw_contention_penalty_us: float
    stream_load_cv: float
    contention_risk: str  # "low" | "medium" | "high"
    confidence: str  # "high" | "medium" | "low"
    peak_concurrent_ws_mb: float = 0.0
    l2_thrashing_risk: str = "low"  # "low" | "medium" | "high"
    node_streams: Dict[str, int] = field(default_factory=dict)
    notes: List[str] = field(default_factory=list)

    def to_dict(self) -> Dict[str, object]:
        return {
            "config": self.config.to_dict(),
            "required_streams": self.required_streams,
            "predicted_makespan_us": round(self.predicted_makespan_us, 2),
            "predicted_speedup": round(self.predicted_speedup, 4),
            "cross_stream_events": self.cross_stream_events,
            "event_overhead_us": round(self.event_overhead_us, 2),
            "sim_overlap_pct": round(self.sim_overlap_pct, 2),
            "peak_aic_blocks": self.peak_aic_blocks,
            "peak_aiv_blocks": self.peak_aiv_blocks,
            "core_wait_us": round(self.core_wait_us, 2),
            "bw_contention_penalty_us": round(self.bw_contention_penalty_us, 2),
            "stream_load_cv": round(self.stream_load_cv, 4),
            "contention_risk": self.contention_risk,
            "peak_concurrent_ws_mb": round(self.peak_concurrent_ws_mb, 2),
            "l2_thrashing_risk": self.l2_thrashing_risk,
            "confidence": self.confidence,
            "notes": self.notes,
        }


def parse_candidate_config(raw: str, *, source: str = "user_extra") -> CandidateConfig:
    """Parse strings like ``default``, ``cv``, ``LoadBalance:4``, ``LoadBalance:4+prof``."""
    text = raw.strip()
    if not text:
        raise ValueError("Empty candidate config")
    low = text.lower()
    if low == "default":
        return CandidateConfig("default", "default", "default", 1, False, source=source)
    if low == "cv":
        return CandidateConfig("cv", "cv", "cv", 2, False, source=source)

    use_prof = False
    base = text
    for suffix in ("+prof", "+profiling", "+weighted"):
        if base.lower().endswith(suffix):
            use_prof = True
            base = base[: -len(suffix)]
            break

    if base.count(":") != 1:
        raise ValueError(
            f"Invalid config {raw!r}: expected default, cv, or Strategy:N[+prof]."
        )
    strat_raw, n_raw = base.split(":", 1)
    strat_low = strat_raw.strip().lower()
    if strat_low in {"loadbalance", "load_balance"}:
        strat = "LoadBalance"
    elif strat_low in {"mainstream", "main_stream"}:
        strat = "MainStream"
    elif strat_low in {"weightedloadbalance", "weighted_load_balance"}:
        strat = "LoadBalance"
        use_prof = True
    else:
        raise ValueError(
            f"Unsupported strategy {strat_raw!r}: expected LoadBalance, MainStream, WeightedLoadBalance, or cv."
        )

    if not n_raw.strip().isdigit():
        raise ValueError(
            f"Invalid stream count in {raw!r}: must be integer in [1, 64]."
        )
    max_streams = int(n_raw.strip())
    if max_streams < 1 or max_streams > 64:
        raise ValueError(f"Stream count out of range [1, 64] in {raw!r}.")

    ge_mode = f"{strat}:{max_streams}"
    label = f"{ge_mode}+prof" if use_prof else ge_mode
    return CandidateConfig(label, ge_mode, strat, max_streams, use_prof, source=source)


def _import_multistream():
    """Import ``multistream`` from installed environment or sibling ``graph-autofusion``."""
    try:
        import multistream  # type: ignore

        return multistream
    except ImportError:
        pass
    for candidate in _candidate_multistream_roots():
        if (candidate / "multistream" / "__init__.py").is_file():
            path_str = str(candidate)
            if path_str not in sys.path:
                sys.path.insert(0, path_str)
            import multistream  # type: ignore

            return multistream
    raise RuntimeError(
        "Could not import 'multistream' package. Please source CANN set_env.sh "
        "(so $ASCEND_HOME_PATH/python/site-packages is on PYTHONPATH), "
        "or set MULTISTREAM_PKG_PATH to the directory containing 'multistream/'."
    )


@contextmanager
def _with_soc_runtime_stub(soc: SocSpec) -> Iterator[None]:
    """Provide a scoped ``rtGetSocSpec`` stub so ``multistream.plan()`` works offline."""
    from multistream.common import runtime_platform  # type: ignore

    prev_cached = runtime_platform._get_soc_spec
    prev_cdll = ctypes.CDLL

    def _stub_get_soc_spec(label, key, buf, max_len):
        if label != b"SoCInfo":
            return 1
        vals = {
            b"ai_core_cnt": str(soc.ai_core_cnt).encode("ascii"),
            b"vector_core_cnt": str(soc.vector_core_cnt).encode("ascii"),
        }
        if key not in vals:
            return 1
        buf.value = vals[key]
        return 0

    class _StubLib:
        rtGetSocSpec = staticmethod(_stub_get_soc_spec)

    def _patched_cdll(name, *args, **kwargs):
        if name == "libruntime.so":
            return _StubLib()
        return prev_cdll(name, *args, **kwargs)

    runtime_platform._get_soc_spec = None
    ctypes.CDLL = _patched_cdll  # type: ignore[assignment]
    try:
        yield
    finally:
        ctypes.CDLL = prev_cdll  # type: ignore[assignment]
        runtime_platform._get_soc_spec = prev_cached


def _plan_cv_streams(graph: GeGraph, metrics: DagMetrics) -> Tuple[Dict[str, int], int]:
    """Exact port of GE ``engine_partitioner.cc::MarkCvParallelAivNodes``."""
    succs: Dict[str, List[str]] = defaultdict(list)
    for edge in graph.edges:
        succs[edge.src].append(edge.dst)

    def _is_aiv(name: str) -> bool:
        en = metrics.enriched_nodes[name]
        return ge_cv_side(en.node) == "AIV"

    def _is_aic(name: str) -> bool:
        en = metrics.enriched_nodes[name]
        return ge_cv_side(en.node) == "AIC"

    reach_cache: Dict[str, Set[str]] = {}

    def _reachable(src: Optional[str], dst: Optional[str]) -> bool:
        if src is None or dst is None:
            return False
        if src == dst:
            return True
        if src not in reach_cache:
            visited: Set[str] = set()
            q = deque(succs.get(src, ()))
            while q:
                cur = q.popleft()
                if cur in visited:
                    continue
                visited.add(cur)
                for nxt in succs.get(cur, ()):
                    if nxt not in visited:
                        q.append(nxt)
            reach_cache[src] = visited
        return dst in reach_cache[src]

    aiv_adj: Dict[str, Tuple[Optional[str], Optional[str]]] = {}
    pending_aivs: List[str] = []
    pre_aic: Optional[str] = None

    for node in graph.nodes:
        name = node.name
        if not metrics.enriched_nodes[name].is_active:
            continue
        if _is_aiv(name):
            aiv_adj[name] = (pre_aic, None)
            pending_aivs.append(name)
        if _is_aic(name):
            for aiv_name in pending_aivs:
                prev_a, after_a = aiv_adj[aiv_name]
                if after_a is None:
                    aiv_adj[aiv_name] = (prev_a, name)
            pending_aivs.clear()
            pre_aic = name

    cv_marked: Set[str] = set()
    for aiv_name, (pre_node, after_node) in aiv_adj.items():
        pre_linked = _reachable(pre_node, aiv_name)
        if pre_linked and after_node is None:
            continue
        if (not pre_linked) or (not _reachable(aiv_name, after_node)):
            cv_marked.add(aiv_name)

    node_streams: Dict[str, int] = {}
    for node in graph.nodes:
        if not metrics.enriched_nodes[node.name].is_active:
            continue
        node_streams[node.name] = 1 if node.name in cv_marked else 0
    used = len(set(node_streams.values())) if node_streams else 1
    return node_streams, max(1, used)


def _plan_multistream_dag(
    graph: GeGraph,
    metrics: DagMetrics,
    config: CandidateConfig,
    soc: SocSpec,
    profiling_csv_path: Optional[str | Path],
) -> Tuple[Dict[str, int], int]:
    """Run ``graph-autofusion/multistream.plan()`` against the parsed GE graph."""
    ms = _import_multistream()
    dag = ms.DAGGraph(graph.name or "ge_graph")
    dag_nodes: Dict[str, object] = {}

    for node in graph.nodes:
        en = metrics.enriched_nodes[node.name]
        dnode = dag.add_node(node.name, node.op_type)
        if dnode is None:
            continue
        dag_nodes[node.name] = dnode

        if node.stream_label:
            dnode.set_stream_label(node.stream_label)

        ct_name = en.effective_core_type
        if ct_name in {"AIC", "AIV", "MIX_AIC", "MIX_AIV"}:
            dnode.set_core_type(ms.CoreType[ct_name])
        else:
            dnode.set_core_type(ms.CoreType.UNKNOWN)

        # Align with GE native _minidag_adapter.py:
        # Only nodes with original stream_id == -1 get zero cost in planning input.
        # NetOutput / structural nodes stay in planning with default cost (-1.0) and
        # skip stream writeback after planning.
        if node.stream_id == -1:
            dnode.set_node_cost(ms.NodeCost(execution_time=0.0))
        else:
            dnode.set_node_cost(
                ms.NodeCost(
                    execution_time=-1.0,
                    cube_block_num=en.cube_block_num,
                    vec_block_num=en.vec_block_num,
                )
            )

    for edge in graph.edges:
        u = dag_nodes.get(edge.src)
        v = dag_nodes.get(edge.dst)
        if u is None or v is None or edge.src == edge.dst:
            continue
        src_p = -1 if edge.is_control else max(0, edge.src_port)
        dst_p = -1 if edge.is_control else max(0, edge.dst_port)
        dag.add_edge(u, src_p, v, dst_p)

    strategy = (
        ms.MergeStrategy.LOAD_BALANCE
        if config.strategy == "LoadBalance"
        else ms.MergeStrategy.MAIN_STREAM
    )
    prof_arg = (
        str(profiling_csv_path)
        if (config.use_profiling and profiling_csv_path)
        else None
    )

    with _with_soc_runtime_stub(soc):
        plan = ms.plan(
            dag,
            max_stream_num=config.max_streams,
            base_stream_id=0,
            merge_strategy=strategy,
            profiling_path=prof_arg,
        )

    node_streams: Dict[str, int] = {}
    for node in graph.nodes:
        en = metrics.enriched_nodes[node.name]
        if not en.is_active:
            continue
        dnode = dag_nodes.get(node.name)
        sid = plan.get_stream_id(dnode) if dnode is not None else ms.INVALID_STREAM_ID
        if sid == ms.INVALID_STREAM_ID or en.is_skipped_by_minidag:
            sid = max(0, node.stream_id)
        node_streams[node.name] = sid

    required = max(1, int(plan.get_required_stream_count()))
    return node_streams, required


def _simulate_schedule(
    graph: GeGraph,
    metrics: DagMetrics,
    node_streams: Dict[str, int],
    config: CandidateConfig,
    required_streams: int,
    soc: SocSpec,
    *,
    baseline_makespan_us: Optional[float] = None,
    event_sync_us: float = DEFAULT_EVENT_SYNC_US,
    fixed_step_overhead_us: float = DEFAULT_FIXED_STEP_OVERHEAD_US,
    stream_launch_us: float = DEFAULT_STREAM_LAUNCH_US,
    kernel_tail_us: float = DEFAULT_KERNEL_TAIL_US,
    kernel_tail_max_frac: float = DEFAULT_KERNEL_TAIL_MAX_FRAC,
    bw_contention_beta: float = DEFAULT_BW_CONTENTION_BETA,
    mte2_bw_threshold: float = DEFAULT_MTE2_BW_THRESHOLD,
    core_contention_exp: float = DEFAULT_CORE_CONTENTION_EXP,
) -> SimulationResult:
    """Ascend block-sharing processor-sharing simulator with tail hiding & HBM contention."""
    active_nodes = [
        n.name
        for n in graph.nodes
        if n.name in node_streams and metrics.enriched_nodes[n.name].duration_us > 0
    ]
    if not active_nodes:
        return SimulationResult(
            config=config,
            required_streams=1,
            predicted_makespan_us=0.0,
            predicted_speedup=1.0,
            cross_stream_events=0,
            event_overhead_us=0.0,
            sim_overlap_pct=0.0,
            peak_aic_blocks=0,
            peak_aiv_blocks=0,
            core_wait_us=0.0,
            bw_contention_penalty_us=0.0,
            stream_load_cv=0.0,
            contention_risk="low",
            confidence="high",
            node_streams=node_streams,
        )

    active_set = set(active_nodes)

    # Collapse edges through zero-duration structural nodes so cross-stream deps are preserved.
    succ_raw: Dict[str, List[str]] = defaultdict(list)
    for edge in graph.edges:
        succ_raw[edge.src].append(edge.dst)

    preds: Dict[str, List[str]] = defaultdict(list)
    succs: Dict[str, List[str]] = defaultdict(list)
    seen_dep: Set[Tuple[str, str]] = set()
    for u in active_nodes:
        q = deque(succ_raw.get(u, ()))
        visited: Set[str] = set()
        while q:
            cur = q.popleft()
            if cur in visited:
                continue
            visited.add(cur)
            if cur in active_set:
                if cur != u and (u, cur) not in seen_dep:
                    seen_dep.add((u, cur))
                    succs[u].append(cur)
                    preds[cur].append(u)
            else:
                for nxt in succ_raw.get(cur, ()):
                    if nxt not in visited:
                        q.append(nxt)

    # Build per-stream FIFO queues strictly in GE graph node order (task_generator.cc).
    # DAG edges are kept in preds/succs to enforce cross-stream dependency timing only.
    stream_queues: Dict[int, deque[str]] = defaultdict(deque)
    for u in active_nodes:
        stream_queues[node_streams[u]].append(u)

    cross_events = sum(1 for u, v in seen_dep if node_streams[u] != node_streams[v])

    aic_cap = max(1, soc.ai_core_cnt)
    aiv_cap = max(0, soc.vector_core_cnt)

    def _effective_blocks(en: EnrichedNode) -> Tuple[int, int]:
        c = min(en.cube_block_num, aic_cap)
        v = min(en.vec_block_num, aiv_cap) if aiv_cap > 0 else 0
        if c == 0 and v == 0:
            if en.effective_core_type == "AIC":
                c = max(1, aic_cap // 2)
            elif en.effective_core_type == "AIV" and aiv_cap > 0:
                v = max(1, aiv_cap // 2)
            elif en.effective_core_type in {"MIX_AIC", "MIX_AIV"}:
                c = max(1, aic_cap // 2)
                v = max(1, aiv_cap // 2) if aiv_cap > 0 else 0
        return c, v

    def _dep_ready_time(
        node_name: str, finished_map: Dict[str, float]
    ) -> Optional[float]:
        ready_t = 0.0
        s_dst = node_streams[node_name]
        for p in preds.get(node_name, ()):
            if p not in finished_map:
                return None
            t = finished_map[p]
            if node_streams[p] != s_dst:
                t += event_sync_us
            if t > ready_t:
                ready_t = t
        return ready_t

    @dataclass
    class _ActiveTask:
        node: str
        sid: int
        start_time: float
        remaining: float
        c_req: int
        v_req: int
        c_eff: float
        v_eff: float
        mte2: float
        ws_mb: float

    now = 0.0
    finished: Dict[str, float] = {}
    stream_busy: Set[int] = set()
    running: List[_ActiveTask] = []
    peak_aic = 0
    peak_aiv = 0
    peak_concurrent_ws_mb = 0.0
    peak_concurrent_streams = 0
    core_wait_total = 0.0
    bw_penalty_total = 0.0
    event_overhead_total = 0.0
    intervals_by_stream: Dict[int, List[Tuple[float, float]]] = defaultdict(list)
    raw_l2 = getattr(soc, "l2_cache_mb", None)
    l2_cap_mb: Optional[float] = (
        max(1.0, float(raw_l2)) if raw_l2 is not None and float(raw_l2) > 0 else None
    )

    while len(finished) < len(active_nodes):
        # Launch every ready stream head immediately (Ascend hardware block-shares across streams)
        earliest_future_ready: Optional[float] = None
        launched_any = False
        for sid, q in sorted(stream_queues.items()):
            if sid in stream_busy or not q:
                continue
            head = q[0]
            dep_t = _dep_ready_time(head, finished)
            if dep_t is None:
                continue
            if dep_t > now + 1e-9:
                if earliest_future_ready is None or dep_t < earliest_future_ready:
                    earliest_future_ready = dep_t
                continue

            en = metrics.enriched_nodes[head]
            stream_queues[sid].popleft()
            stream_busy.add(sid)

            has_cross_pred = any(node_streams[p] != sid for p in preds.get(head, ()))
            if has_cross_pred and abs(dep_t - now) <= event_sync_us + 1e-6:
                event_overhead_total += event_sync_us

            c_req, v_req = _effective_blocks(en)
            tail_frac = min(
                kernel_tail_max_frac, kernel_tail_us / max(en.duration_us, 0.5)
            )
            c_eff = c_req * (1.0 - tail_frac)
            v_eff = v_req * (1.0 - tail_frac)
            running.append(
                _ActiveTask(
                    node=head,
                    sid=sid,
                    start_time=now,
                    remaining=en.duration_us,
                    c_req=c_req,
                    v_req=v_req,
                    c_eff=c_eff,
                    v_eff=v_eff,
                    mte2=en.max_mte2_ratio,
                    ws_mb=en.working_set_bytes / (1024.0 * 1024.0),
                )
            )
            launched_any = True

        if running:
            cur_aic = min(aic_cap, sum(t.c_req for t in running))
            cur_aiv = min(aiv_cap, sum(t.v_req for t in running)) if aiv_cap > 0 else 0
            peak_aic = max(peak_aic, cur_aic)
            peak_aiv = max(peak_aiv, cur_aiv)
            cur_ws_mb = sum(t.ws_mb for t in running)
            peak_concurrent_ws_mb = max(peak_concurrent_ws_mb, cur_ws_mb)
            peak_concurrent_streams = max(peak_concurrent_streams, len(running))

            # Compute instantaneous processor-sharing rates for all running tasks.
            # Core-throttled tasks only issue HBM/MTE2 traffic in proportion to r_core.
            sum_c_eff = sum(t.c_eff for t in running)
            sum_v_eff = sum(t.v_eff for t in running)
            multi_active = len(running) > 1
            l2_pressure = (cur_ws_mb / l2_cap_mb) if l2_cap_mb is not None else 0.0

            r_cores: List[float] = []
            for task in running:
                r_aic = (
                    min(1.0, (aic_cap / sum_c_eff) ** core_contention_exp)
                    if (task.c_eff > 0 and sum_c_eff > aic_cap)
                    else 1.0
                )
                r_aiv = (
                    min(1.0, (aiv_cap / sum_v_eff) ** core_contention_exp)
                    if (task.v_eff > 0 and aiv_cap > 0 and sum_v_eff > aiv_cap)
                    else 1.0
                )
                r_cores.append(min(r_aic, r_aiv))

            sum_eff_mte2 = sum(rc * t.mte2 for t, rc in zip(running, r_cores))

            rates: List[Tuple[float, float, float]] = []
            min_finish_dt = float("inf")
            for task, r_core in zip(running, r_cores):
                bw_drag = 0.0
                if (
                    multi_active
                    and task.mte2 > 0.15
                    and sum_eff_mte2 > mte2_bw_threshold
                ):
                    bw_drag += (
                        bw_contention_beta
                        * task.mte2
                        * (sum_eff_mte2 - mte2_bw_threshold)
                    )
                if multi_active and task.mte2 >= 0.45:
                    if l2_pressure > 0.25:
                        bw_drag += 0.35 * (l2_pressure - 0.25)
                    if metrics.high_mte2_duration_ratio >= 0.45:
                        bw_drag += 0.08 * (len(running) - 1) * task.mte2
                r_bw = 1.0 / (1.0 + bw_drag) if bw_drag > 0.0 else 1.0
                rate = max(0.05, r_core * r_bw)
                rates.append((rate, r_core, r_bw))
                dt_t = task.remaining / rate
                if dt_t < min_finish_dt:
                    min_finish_dt = dt_t

            step_dt = min_finish_dt
            if earliest_future_ready is not None:
                fut_dt = max(0.0, earliest_future_ready - now)
                if fut_dt < step_dt:
                    step_dt = fut_dt

            now += step_dt
            still_running: List[_ActiveTask] = []
            for task, (rate, r_core, r_bw) in zip(running, rates):
                task.remaining -= rate * step_dt
                if multi_active:
                    core_wait_total += (1.0 - r_core) * step_dt
                    bw_penalty_total += r_core * (1.0 - r_bw) * step_dt
                if task.remaining <= 1e-7:
                    finished[task.node] = now
                    stream_busy.discard(task.sid)
                    intervals_by_stream[task.sid].append((task.start_time, now))
                else:
                    still_running.append(task)
            running = still_running
        elif earliest_future_ready is not None:
            now = earliest_future_ready
        elif not launched_any:
            # Deadlock guard for malformed cyclic graphs
            forced = False
            for sid, q in sorted(stream_queues.items()):
                if q:
                    head = q.popleft()
                    dur = metrics.enriched_nodes[head].duration_us
                    finished[head] = now + dur
                    intervals_by_stream[sid].append((now, now + dur))
                    now += dur
                    forced = True
                    break
            if not forced:
                break

    kernel_makespan = max(finished.values(), default=0.0)
    serial_us = metrics.serial_duration_us
    active_stream_cnt = max(1, len(intervals_by_stream))
    extra_stream_oh = (
        0.0
        if config.strategy == "default"
        else max(0, active_stream_cnt - 1) * stream_launch_us
    )
    default_total_us = (
        baseline_makespan_us
        if baseline_makespan_us is not None and baseline_makespan_us > 0
        else (serial_us + fixed_step_overhead_us)
    )
    makespan = kernel_makespan + fixed_step_overhead_us + extra_stream_oh
    speedup = (
        1.0
        if config.strategy == "default"
        else ((default_total_us / makespan) if makespan > 0 else 1.0)
    )

    # Compute simulated overlap_pct (non-main streams overlapping with main stream)
    sim_overlap_pct = _compute_sim_overlap_pct(intervals_by_stream)

    # Stream load balance CV
    stream_loads = []
    for ivs in intervals_by_stream.values():
        if ivs:
            stream_loads.append(sum(e - s for s, e in ivs))
    if len(stream_loads) > 1 and statistics.mean(stream_loads) > 0:
        load_cv = statistics.pstdev(stream_loads) / statistics.mean(stream_loads)
    else:
        load_cv = 0.0

    # L2 cache working-set thrashing risk
    if config.strategy == "default" or peak_concurrent_streams <= 1:
        l2_risk = "low"
    elif l2_cap_mb is None:
        l2_risk = "unknown"
    elif peak_concurrent_ws_mb >= 0.50 * l2_cap_mb or (
        metrics.high_mte2_duration_ratio >= 0.45 and peak_concurrent_streams >= 4
    ):
        l2_risk = "high"
    elif peak_concurrent_ws_mb >= 0.25 * l2_cap_mb or (
        metrics.high_mte2_duration_ratio >= 0.45 and peak_concurrent_streams >= 2
    ):
        l2_risk = "medium"
    else:
        l2_risk = "low"

    # Contention risk & confidence heuristics
    notes: List[str] = []
    if (
        bw_penalty_total > 0.08 * serial_us
        or core_wait_total > 0.25 * serial_us
        or l2_risk == "high"
    ):
        risk = "high"
        notes.append(
            "High simulated core contention or L2/memory pressure; verify on board before adopting."
        )
    elif (
        bw_penalty_total > 0.03 * serial_us
        or core_wait_total > 0.10 * serial_us
        or l2_risk == "medium"
    ):
        risk = "medium"
        notes.append("Moderate resource contention detected across concurrent streams.")
    else:
        risk = "low"

    if l2_risk in {"medium", "high"} and l2_cap_mb is not None:
        notes.append(
            f"L2 cache thrashing risk ({l2_risk}): peak concurrent working set "
            f"{peak_concurrent_ws_mb:.1f}MB across {peak_concurrent_streams} streams "
            f"(L2={l2_cap_mb:.0f}MB)."
        )
    elif l2_risk == "unknown":
        notes.append(
            "L2 cache capacity unavailable from SoC INI/Runtime; L2 thrashing risk marked unknown."
        )

    if metrics.profile_match_ratio < 0.5:
        confidence = "low"
        notes.append(
            f"Low profiling match ratio ({metrics.profile_match_ratio:.0%}); estimates rely on fallback op costs."
        )
    elif risk == "high":
        confidence = "low"
    elif risk == "medium" or metrics.high_mte2_duration_ratio >= 0.45:
        confidence = "medium"
    else:
        confidence = "high"

    return SimulationResult(
        config=config,
        required_streams=required_streams,
        predicted_makespan_us=makespan,
        predicted_speedup=speedup,
        cross_stream_events=cross_events,
        event_overhead_us=event_overhead_total,
        sim_overlap_pct=sim_overlap_pct,
        peak_aic_blocks=peak_aic,
        peak_aiv_blocks=peak_aiv,
        core_wait_us=core_wait_total,
        bw_contention_penalty_us=bw_penalty_total,
        stream_load_cv=load_cv,
        contention_risk=risk,
        confidence=confidence,
        peak_concurrent_ws_mb=peak_concurrent_ws_mb,
        l2_thrashing_risk=l2_risk,
        node_streams=node_streams,
        notes=notes,
    )


def _merge_iv(ivs: Sequence[Tuple[float, float]]) -> List[Tuple[float, float]]:
    ordered = sorted((s, e) for s, e in ivs if e > s)
    if not ordered:
        return []
    merged = [ordered[0]]
    for s, e in ordered[1:]:
        ps, pe = merged[-1]
        if s <= pe:
            merged[-1] = (ps, max(pe, e))
        else:
            merged.append((s, e))
    return merged


def _compute_sim_overlap_pct(
    intervals_by_stream: Dict[int, List[Tuple[float, float]]],
) -> float:
    if len(intervals_by_stream) <= 1:
        return 0.0
    # Heaviest stream as main, union of all others as side
    main_sid = max(
        intervals_by_stream.keys(),
        key=lambda sid: sum(e - s for s, e in intervals_by_stream[sid]),
    )
    main_busy = _merge_iv(intervals_by_stream[main_sid])
    side_raw: List[Tuple[float, float]] = []
    for sid, ivs in intervals_by_stream.items():
        if sid != main_sid:
            side_raw.extend(ivs)
    side_busy = _merge_iv(side_raw)
    side_len = sum(e - s for s, e in side_busy)
    if side_len <= 0:
        return 0.0
    overlap = 0.0
    i = j = 0
    while i < len(main_busy) and j < len(side_busy):
        s = max(main_busy[i][0], side_busy[j][0])
        e = min(main_busy[i][1], side_busy[j][1])
        if e > s:
            overlap += e - s
        if main_busy[i][1] < side_busy[j][1]:
            i += 1
        else:
            j += 1
    return (overlap / side_len) * 100.0


def _extract_baseline_streams(
    graph: GeGraph, metrics: DagMetrics
) -> Tuple[Dict[str, int], int]:
    """Extract actual baseline stream assignment from GE graph or profiling."""
    graph_streams: Dict[str, int] = {}
    for node in graph.nodes:
        en = metrics.enriched_nodes[node.name]
        if not en.is_active:
            continue
        graph_streams[node.name] = max(0, node.stream_id)
    distinct_graph = {sid for sid in graph_streams.values()}
    if len(distinct_graph) > 1:
        return graph_streams, len(distinct_graph)

    # Fallback: check whether profiling itself observed pre-existing multi-stream execution
    prof_streams: Dict[str, int] = {}
    for node in graph.nodes:
        en = metrics.enriched_nodes[node.name]
        if not en.is_active:
            continue
        if en.profile is not None and en.profile.stream_ids:
            prof_streams[node.name] = en.profile.stream_ids[0]
        else:
            prof_streams[node.name] = graph_streams.get(node.name, 0)
    distinct_prof = {sid for sid in prof_streams.values()}
    if len(distinct_prof) > 1:
        return prof_streams, len(distinct_prof)
    return graph_streams, max(1, len(distinct_graph))


def simulate_candidate(
    graph: GeGraph,
    metrics: DagMetrics,
    config: CandidateConfig,
    soc: SocSpec,
    *,
    profiling_csv_path: Optional[str | Path] = None,
    event_sync_us: float = DEFAULT_EVENT_SYNC_US,
    baseline_makespan_us: Optional[float] = None,
) -> SimulationResult:
    """Plan streams for ``config`` and run the resource-aware schedule simulation."""
    if config.strategy == "default":
        node_streams, required = _extract_baseline_streams(graph, metrics)
        return _simulate_schedule(
            graph,
            metrics,
            node_streams,
            config,
            required,
            soc,
            event_sync_us=event_sync_us,
        )

    if baseline_makespan_us is None:
        base_streams, base_req = _extract_baseline_streams(graph, metrics)
        if base_req > 1:
            base_cfg = CandidateConfig(
                "default", "default", "default", 1, False, source="baseline"
            )
            base_sim = _simulate_schedule(
                graph,
                metrics,
                base_streams,
                base_cfg,
                base_req,
                soc,
                event_sync_us=event_sync_us,
            )
            baseline_makespan_us = base_sim.predicted_makespan_us

    if config.strategy == "cv":
        node_streams, required = _plan_cv_streams(graph, metrics)
    else:
        node_streams, required = _plan_multistream_dag(
            graph, metrics, config, soc, profiling_csv_path
        )

    return _simulate_schedule(
        graph,
        metrics,
        node_streams,
        config,
        required,
        soc,
        baseline_makespan_us=baseline_makespan_us,
        event_sync_us=event_sync_us,
    )
