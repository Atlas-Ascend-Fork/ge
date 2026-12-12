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

"""Static-shape multi-stream configuration recommender (per-graph & global)."""

from __future__ import annotations

from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence

from ..parsers.ge_proto_parser import GeGraph
from ..parsers.soc_detector import SocSpec
from .dag_metrics import DagMetrics, ge_cv_side
from .simulator import (
    DEFAULT_EVENT_SYNC_US,
    CandidateConfig,
    SimulationResult,
    parse_candidate_config,
    simulate_candidate,
)

MIN_RECOMMEND_SPEEDUP = 1.05


@dataclass
class GraphRecommendation:
    graph_name: str
    is_dynamic: bool
    skipped_reason: str = ""
    recommended_config: str = "default"
    recommended_ge_mode: str = "default"
    requires_profiling_env: bool = False
    predicted_speedup: float = 1.0
    confidence: str = "high"
    top_candidates: List[SimulationResult] = field(default_factory=list)
    all_simulations: List[SimulationResult] = field(default_factory=list)
    rationale: List[str] = field(default_factory=list)

    def to_dict(self) -> Dict[str, object]:
        return {
            "graph_name": self.graph_name,
            "is_dynamic": self.is_dynamic,
            "skipped_reason": self.skipped_reason,
            "recommended_config": self.recommended_config,
            "recommended_ge_mode": self.recommended_ge_mode,
            "requires_profiling_env": self.requires_profiling_env,
            "predicted_speedup": round(self.predicted_speedup, 4),
            "confidence": self.confidence,
            "top_candidates": [c.to_dict() for c in self.top_candidates],
            "all_simulations": [c.to_dict() for c in self.all_simulations],
            "rationale": self.rationale,
        }


@dataclass
class GlobalRecommendation:
    recommended_config: str
    recommended_ge_mode: str
    requires_profiling_env: bool
    weighted_predicted_speedup: float
    confidence: str
    ranked_configs: List[Dict[str, object]] = field(default_factory=list)
    top_candidates: List[str] = field(default_factory=list)
    rationale: List[str] = field(default_factory=list)
    min_speedup: float = MIN_RECOMMEND_SPEEDUP

    def to_dict(self) -> Dict[str, object]:
        return {
            "recommended_config": self.recommended_config,
            "recommended_ge_mode": self.recommended_ge_mode,
            "requires_profiling_env": self.requires_profiling_env,
            "weighted_predicted_speedup": round(self.weighted_predicted_speedup, 4),
            "confidence": self.confidence,
            "min_speedup": round(self.min_speedup, 4),
            "top_candidates": self.top_candidates,
            "ranked_configs": self.ranked_configs,
            "rationale": self.rationale,
        }


def _select_stream_counts(width: int) -> List[int]:
    """Prune candidate stream counts from DAG minimum path cover width."""
    cap = min(max(width, 1), 16)
    if cap <= 1:
        return []
    anchors = [2, 3, 4, 6, 8, 12, 16]
    counts = [n for n in anchors if 2 <= n <= cap]
    if cap not in counts and cap >= 2:
        counts.append(cap)
    return sorted(set(counts))


def _build_candidate_pool(
    metrics: DagMetrics,
    *,
    has_profiling_csv: bool,
    extra_configs: Sequence[CandidateConfig],
    pruned_to_default: bool,
) -> List[CandidateConfig]:
    pool: List[CandidateConfig] = [
        CandidateConfig("default", "default", "default", 1, False, source="baseline")
    ]
    seen = {"default"}

    def _add(cfg: CandidateConfig) -> None:
        if cfg.label not in seen:
            seen.add(cfg.label)
            pool.append(cfg)

    if not pruned_to_default:
        # Align CV enumeration with GE native stream_utils.cc:
        # MIX_AIC maps to AIC side, MIX_AIV maps to AIV side, requiring _cube_vector_core_type.
        has_cv_aic = any(
            ge_cv_side(en.node) == "AIC"
            for en in metrics.enriched_nodes.values()
            if en.is_active and en.duration_us > 0
        )
        has_cv_aiv = any(
            ge_cv_side(en.node) == "AIV"
            for en in metrics.enriched_nodes.values()
            if en.is_active and en.duration_us > 0
        )
        if has_cv_aic and has_cv_aiv:
            _add(CandidateConfig("cv", "cv", "cv", 2, False, source="auto"))

        for n in _select_stream_counts(metrics.min_path_cover_width):
            _add(
                CandidateConfig(
                    f"LoadBalance:{n}",
                    f"LoadBalance:{n}",
                    "LoadBalance",
                    n,
                    False,
                    source="auto",
                )
            )
            _add(
                CandidateConfig(
                    f"MainStream:{n}",
                    f"MainStream:{n}",
                    "MainStream",
                    n,
                    False,
                    source="auto",
                )
            )
            if has_profiling_csv:
                _add(
                    CandidateConfig(
                        f"LoadBalance:{n}+prof",
                        f"LoadBalance:{n}",
                        "LoadBalance",
                        n,
                        True,
                        source="auto",
                    )
                )

    # Always include user-specified extra configs so they appear in simulation comparison!
    for extra in extra_configs:
        _add(extra)

    return pool


_STRATEGY_TIE_ORDER = {
    "default": 0,
    "cv": 1,
    "LoadBalance": 2,
    "MainStream": 3,
}


def _config_tie_key(cfg: CandidateConfig) -> tuple:
    """Deterministic tie-breaker preferring simpler configs (smaller int N, unweighted)."""
    return (
        0 if cfg.label == "default" else 1,
        cfg.max_streams,
        1 if cfg.use_profiling else 0,
        _STRATEGY_TIE_ORDER.get(cfg.strategy, 9),
        cfg.label,
    )


def _sim_rank_key(res: SimulationResult):
    """Rank primarily by makespan, breaking near-ties toward fewer streams & lower events."""
    return (
        round(res.predicted_makespan_us, 2),
        res.required_streams,
        res.cross_stream_events,
        _config_tie_key(res.config),
    )


def _diversity_tier(strategy: str, max_streams: int) -> str:
    """Coarse stream-count / strategy tier for diverse Top-K verification coverage."""
    if strategy == "cv":
        return "cv"
    if max_streams <= 2:
        return "low"
    if max_streams <= 6:
        return "mid"
    return "high"


def select_diverse_top_k(
    ordered_items: Sequence[object],
    *,
    k: int,
    get_strategy_and_streams,
) -> List[object]:
    """Select Top-K candidates keeping #1 intact while diversifying tiers/stream counts.

    Pass 1 picks the best candidate from each coarse tier (cv / low / mid / high).
    Pass 2 picks additional distinct (strategy_family, max_streams) buckets.
    Pass 3 backfills remaining slots strictly by simulation rank order.
    """
    if k <= 0 or not ordered_items:
        return []
    picked: List[object] = []
    picked_ids: set[int] = set()
    seen_tiers: set[str] = set()
    seen_buckets: set[tuple] = set()

    # Pass 1: distinct coarse scale tiers
    for idx, item in enumerate(ordered_items):
        if len(picked) >= k:
            break
        strat, n_str = get_strategy_and_streams(item)
        tier = _diversity_tier(strat, n_str)
        if tier in seen_tiers:
            continue
        seen_tiers.add(tier)
        seen_buckets.add(("cv" if strat == "cv" else "dag", n_str))
        picked.append(item)
        picked_ids.add(idx)

    # Pass 2: distinct stream-count buckets within already-seen tiers
    for idx, item in enumerate(ordered_items):
        if len(picked) >= k:
            break
        if idx in picked_ids:
            continue
        strat, n_str = get_strategy_and_streams(item)
        bucket = ("cv" if strat == "cv" else "dag", n_str)
        if bucket in seen_buckets:
            continue
        seen_buckets.add(bucket)
        picked.append(item)
        picked_ids.add(idx)

    # Pass 3: backfill strictly by rank order
    for idx, item in enumerate(ordered_items):
        if len(picked) >= k:
            break
        if idx in picked_ids:
            continue
        picked.append(item)
        picked_ids.add(idx)

    return picked


def recommend_for_static_graph(
    graph: GeGraph,
    metrics: DagMetrics,
    soc: SocSpec,
    *,
    profiling_csv_path: Optional[str | Path] = None,
    extra_configs: Sequence[CandidateConfig] = (),
    top_k: int = 3,
    min_speedup: float = MIN_RECOMMEND_SPEEDUP,
    event_sync_us: float = DEFAULT_EVENT_SYNC_US,
) -> GraphRecommendation:
    """Prune, simulate, and recommend optimal GE multi-stream configs for one static graph."""
    rationale: List[str] = []
    pruned = False

    if metrics.active_compute_nodes < 2 or metrics.serial_duration_us <= 0:
        pruned = True
        rationale.append(
            "Active compute node count < 2; multi-stream is not applicable."
        )
    elif metrics.theoretical_speedup < min_speedup:
        pruned = True
        rationale.append(
            f"DAG theoretical speedup upper bound is only {metrics.theoretical_speedup:.2f}x "
            f"(serial={metrics.serial_duration_us:.1f}us vs critical_path={metrics.critical_path_us:.1f}us), "
            f"below threshold {min_speedup:.2f}x; pruned to default."
        )
    elif metrics.min_path_cover_width <= 1:
        pruned = True
        rationale.append(
            "Minimum path cover width is 1 (purely sequential chain); pruned to default."
        )

    pool = _build_candidate_pool(
        metrics,
        has_profiling_csv=bool(profiling_csv_path),
        extra_configs=extra_configs,
        pruned_to_default=pruned,
    )

    default_cfg = next(cfg for cfg in pool if cfg.label == "default")
    default_sim = simulate_candidate(
        graph,
        metrics,
        default_cfg,
        soc,
        profiling_csv_path=profiling_csv_path,
        event_sync_us=event_sync_us,
    )
    sims = [default_sim]
    for cfg in pool:
        if cfg.label == "default":
            continue
        sims.append(
            simulate_candidate(
                graph,
                metrics,
                cfg,
                soc,
                profiling_csv_path=profiling_csv_path,
                event_sync_us=event_sync_us,
                baseline_makespan_us=default_sim.predicted_makespan_us,
            )
        )

    non_default = sorted(
        (s for s in sims if s.config.label != "default"),
        key=_sim_rank_key,
    )
    all_ranked = sorted(sims, key=_sim_rank_key)

    qualifying = [s for s in non_default if s.predicted_speedup >= min_speedup]
    if qualifying and not pruned:
        best = qualifying[0]
        rec_cfg = best.config.label
        rec_mode = best.config.ge_mode
        req_prof = best.config.use_profiling
        pred_sp = best.predicted_speedup
        conf = best.confidence
        rationale.append(
            f"Selected {rec_cfg}: predicted makespan {best.predicted_makespan_us:.1f}us "
            f"vs default {default_sim.predicted_makespan_us:.1f}us "
            f"({pred_sp:.2f}x speedup, {best.required_streams} streams, "
            f"{best.cross_stream_events} cross-stream events, contention={best.contention_risk})."
        )
        if req_prof:
            rationale.append(
                "Weighted LoadBalance outperformed unweighted strategies; set MINIDAG_PROFILING_PATH "
                "to the steady-state op_profile_clean.csv."
            )
        top_list = select_diverse_top_k(
            qualifying,
            k=max(1, top_k),
            get_strategy_and_streams=lambda s: (
                s.config.strategy,
                s.config.max_streams,
            ),
        )
    else:
        rec_cfg = "default"
        rec_mode = "default"
        req_prof = False
        pred_sp = 1.0
        conf = "high"
        if not pruned and non_default:
            best_try = non_default[0]
            rationale.append(
                f"Best multi-stream candidate ({best_try.config.label}) achieved only "
                f"{best_try.predicted_speedup:.2f}x predicted speedup (< {min_speedup:.2f}x threshold) "
                f"after core/bandwidth/event modeling; keeping default."
            )
        top_list = select_diverse_top_k(
            non_default,
            k=max(0, top_k),
            get_strategy_and_streams=lambda s: (
                s.config.strategy,
                s.config.max_streams,
            ),
        )

    return GraphRecommendation(
        graph_name=graph.name,
        is_dynamic=False,
        recommended_config=rec_cfg,
        recommended_ge_mode=rec_mode,
        requires_profiling_env=req_prof,
        predicted_speedup=pred_sp,
        confidence=conf,
        top_candidates=top_list,
        all_simulations=all_ranked,
        rationale=rationale,
    )


def recommend_global_config(
    graph_recs: Sequence[GraphRecommendation],
    metrics_by_graph: Dict[str, DagMetrics],
    *,
    min_speedup: float = MIN_RECOMMEND_SPEEDUP,
    graphs_by_name: Optional[Dict[str, GeGraph]] = None,
    soc: Optional[SocSpec] = None,
    profiling_csv_path: Optional[str | Path] = None,
    event_sync_us: float = DEFAULT_EVENT_SYNC_US,
) -> GlobalRecommendation:
    """Aggregate per-graph simulations into a single weighted global recommendation."""
    static_recs = [r for r in graph_recs if not r.is_dynamic and r.all_simulations]
    if not static_recs:
        return GlobalRecommendation(
            recommended_config="default",
            recommended_ge_mode="default",
            requires_profiling_env=False,
            weighted_predicted_speedup=1.0,
            confidence="high",
            min_speedup=min_speedup,
            rationale=[
                "No static-shape graphs eligible for multi-stream configuration."
            ],
        )

    # Collect union of all simulated config labels across static graphs
    all_labels: List[str] = []
    cfg_by_label: Dict[str, CandidateConfig] = {}
    seen: set[str] = set()
    for rec in static_recs:
        for sim in rec.all_simulations:
            if sim.config.label not in seen:
                seen.add(sim.config.label)
                all_labels.append(sim.config.label)
                cfg_by_label[sim.config.label] = sim.config

    # Compute total baseline makespan across all static graphs
    total_default_us = 0.0
    sim_lookup: Dict[str, Dict[str, SimulationResult]] = {}
    for rec in static_recs:
        lookup = {s.config.label: s for s in rec.all_simulations}
        sim_lookup[rec.graph_name] = lookup
        total_default_us += lookup["default"].predicted_makespan_us

    # Evaluate every union candidate on every participating static graph (no default substitution).
    if graphs_by_name and soc is not None:
        for rec in static_recs:
            g_obj = graphs_by_name.get(rec.graph_name)
            g_metrics = metrics_by_graph.get(rec.graph_name)
            if g_obj is None or g_metrics is None:
                continue
            lookup = sim_lookup[rec.graph_name]
            base_us = lookup["default"].predicted_makespan_us
            for label in all_labels:
                if label in lookup:
                    continue
                cand_cfg = cfg_by_label.get(label) or parse_candidate_config(
                    label, source="auto"
                )
                sim = simulate_candidate(
                    g_obj,
                    g_metrics,
                    cand_cfg,
                    soc,
                    profiling_csv_path=profiling_csv_path,
                    event_sync_us=event_sync_us,
                    baseline_makespan_us=base_us,
                )
                lookup[label] = sim
                rec.all_simulations.append(sim)

    ranked: List[Dict[str, object]] = []
    for label in all_labels:
        total_us = 0.0
        cfg_obj: Optional[CandidateConfig] = None
        confs: List[str] = []
        total_streams = 0
        total_events = 0
        for rec in static_recs:
            lookup = sim_lookup[rec.graph_name]
            sim = lookup.get(label)
            if sim is None:
                # Fallback only when caller omitted graphs_by_name/soc: prefer an
                # equivalent same-strategy config with smaller/equal stream cap if any.
                cand_cfg = cfg_by_label.get(label) or parse_candidate_config(
                    label, source="auto"
                )
                same_strat = [
                    s
                    for s in lookup.values()
                    if s.config.strategy == cand_cfg.strategy
                    and s.config.use_profiling == cand_cfg.use_profiling
                    and s.config.max_streams <= cand_cfg.max_streams
                ]
                if same_strat:
                    sim = max(same_strat, key=lambda s: s.config.max_streams)
                else:
                    sim = lookup["default"]
            total_us += sim.predicted_makespan_us
            total_streams += sim.required_streams
            total_events += sim.cross_stream_events
            if cfg_obj is None and label in lookup:
                cfg_obj = sim.config
            confs.append(sim.confidence)
        speedup = (total_default_us / total_us) if total_us > 0 else 1.0
        if cfg_obj is None:
            cfg_obj = parse_candidate_config(label, source="auto")
        agg_conf = (
            "low" if "low" in confs else ("medium" if "medium" in confs else "high")
        )
        ranked.append(
            {
                "config": cfg_obj.label,
                "ge_mode": cfg_obj.ge_mode,
                "use_profiling": cfg_obj.use_profiling,
                "max_streams": cfg_obj.max_streams,
                "strategy": cfg_obj.strategy,
                "source": cfg_obj.source,
                "total_required_streams": total_streams,
                "total_cross_stream_events": total_events,
                "total_predicted_makespan_us": round(total_us, 2),
                "weighted_predicted_speedup": round(speedup, 4),
                "confidence": agg_conf,
            }
        )

    ranked.sort(
        key=lambda row: (
            row["total_predicted_makespan_us"],
            row["total_required_streams"],
            row["total_cross_stream_events"],
            0 if row["config"] == "default" else 1,
            int(row["max_streams"]),
            1 if row["use_profiling"] else 0,
            _STRATEGY_TIE_ORDER.get(str(row["strategy"]), 9),
            row["config"],
        )
    )

    non_default_qualifying = [
        row
        for row in ranked
        if row["config"] != "default"
        and float(row["weighted_predicted_speedup"]) >= min_speedup
    ]
    if non_default_qualifying:
        best = non_default_qualifying[0]
        diverse_rows = select_diverse_top_k(
            non_default_qualifying,
            k=len(non_default_qualifying),
            get_strategy_and_streams=lambda r: (
                str(r.get("strategy", "")),
                int(r.get("max_streams", 1)),
            ),
        )
        top_cands = [str(r["config"]) for r in diverse_rows]
        rationale = [
            f"Across {len(static_recs)} static graph(s), {best['config']} minimizes total weighted "
            f"makespan ({best['total_predicted_makespan_us']}us vs default {total_default_us:.2f}us, "
            f"{best['weighted_predicted_speedup']}x)."
        ]
        if len(static_recs) > 1:
            distinct_per_graph = {r.recommended_config for r in static_recs}
            if len(distinct_per_graph) > 1:
                rationale.append(
                    "Different graphs prefer different modes; for maximum gain, consider applying "
                    "per-graph attributes via Custom Pass."
                )
        return GlobalRecommendation(
            recommended_config=str(best["config"]),
            recommended_ge_mode=str(best["ge_mode"]),
            requires_profiling_env=bool(best["use_profiling"]),
            weighted_predicted_speedup=float(best["weighted_predicted_speedup"]),
            confidence=str(best["confidence"]),
            min_speedup=min_speedup,
            ranked_configs=ranked,
            top_candidates=top_cands,
            rationale=rationale,
        )

    return GlobalRecommendation(
        recommended_config="default",
        recommended_ge_mode="default",
        requires_profiling_env=False,
        weighted_predicted_speedup=1.0,
        confidence="high",
        min_speedup=min_speedup,
        ranked_configs=ranked,
        top_candidates=["default"],
        rationale=[
            f"No single global multi-stream configuration reaches >= {min_speedup:.2f}x across static graphs; "
            "keeping default."
        ],
    )
