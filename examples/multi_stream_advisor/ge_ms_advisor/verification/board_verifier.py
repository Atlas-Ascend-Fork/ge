#!/usr/bin/env python3
# -*- coding: utf-8 -*-
# ----------------------------------------------------------------------------
# Copyright (c) 2026 Huawei Technologies Co., Ltd.
# This program is free software, you can redistribute it and/or modify it under the terms and conditions of
# CANN Open Software License Agreement Version 2.0 (the "License").
# Please refer to the License for details. You may not use this file except in compliance with the License.
# THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND, EITHER EXPRESS OR IMPLIED,
# INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT, MERCHANTABILITY, OR FITNESS FOR A PARTICULAR PURPOSE.
# See LICENSE in the root of the software repository for the full text of the License.
# ----------------------------------------------------------------------------

"""Lightweight on-board verification orchestrator.

Instead of brute-force sweeping all strategies x stream counts, verifies only:
``[default] + recommended Top-K + user --extra-configs`` (deduplicated),
delegating execution, STEP log parsing, and data-quality gates to GE's
``ge/examples/multi_stream_autotune/ge_ms_autotune.py``.
"""

from __future__ import annotations

import csv
import json
import math
import os
import statistics
import subprocess
import sys
import uuid
from collections import defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Dict, List, Optional, Sequence, Tuple

from ..analysis.graph_classifier import discover_graphs_from_dir
from ..analysis.no_benefit_analyzer import (
    MismatchDiagnosis,
    diagnose_post_verify_mismatch,
    normalize_ge_graph_identity,
)
from ..analysis.recommender import GlobalRecommendation
from ..analysis.simulator import CandidateConfig, parse_candidate_config
from ..collectors.local_collector import LocalCollector
from ..parsers.ge_proto_parser import parse_ge_proto_file
from ..parsers.profiling_parser import ProfilingDataset, parse_profiling_csv

DEFAULT_AUTOTUNE_SCRIPT = (
    Path(__file__).resolve().parents[3] / "multi_stream_autotune" / "ge_ms_autotune.py"
)
POSITIVE_SPEEDUP = 1.05
NEUTRAL_SPEEDUP = 0.98
DEFAULT_EARLY_STOP_RATIO = 0.80
DEFAULT_EARLY_STOP_MIN_SPEEDUP = 1.10


@dataclass(frozen=True)
class VerificationCandidate:
    config: CandidateConfig
    origin: str  # "baseline" | "recommended#1" | "recommended#2" | "user_extra"
    must_verify: bool = False

    def to_dict(self) -> Dict[str, object]:
        return {
            "label": self.config.label,
            "ge_mode": self.config.ge_mode,
            "use_profiling": self.config.use_profiling,
            "origin": self.origin,
            "must_verify": self.must_verify,
        }


@dataclass
class VerificationEntry:
    label: str
    ge_mode: str
    use_profiling: bool
    origin: str
    valid_runs: int
    total_runs: int
    steps: int
    mean_us: Optional[float]
    median_us: Optional[float]
    p90_us: Optional[float]
    cv: Optional[float]
    actual_speedup: Optional[float]
    predicted_speedup: Optional[float]
    verdict: str
    reasons: str = ""
    realized_gain_ratio: Optional[float] = None

    def to_dict(self) -> Dict[str, object]:
        return {
            "label": self.label,
            "ge_mode": self.ge_mode,
            "use_profiling": self.use_profiling,
            "origin": self.origin,
            "valid_runs": self.valid_runs,
            "total_runs": self.total_runs,
            "steps": self.steps,
            "mean_us": self.mean_us,
            "median_us": self.median_us,
            "p90_us": self.p90_us,
            "cv": self.cv,
            "actual_speedup": round(self.actual_speedup, 4)
            if self.actual_speedup
            else None,
            "predicted_speedup": round(self.predicted_speedup, 4)
            if self.predicted_speedup
            else None,
            "realized_gain_ratio": round(self.realized_gain_ratio, 4)
            if self.realized_gain_ratio is not None
            else None,
            "verdict": self.verdict,
            "reasons": self.reasons,
        }


@dataclass
class VerificationReport:
    executed: bool
    verified: bool = True
    failure_reason: str = ""
    skipped_reason: str = ""
    measurement_scope: str = "single_graph"
    measured_objects: List[str] = field(default_factory=list)
    candidates: List[VerificationCandidate] = field(default_factory=list)
    entries: List[VerificationEntry] = field(default_factory=list)
    winner_label: str = "default"
    winner_ge_mode: str = "default"
    winner_requires_profiling_env: bool = False
    winner_speedup: float = 1.0
    rolled_back_to_default: bool = False
    early_stop_enabled: bool = True
    early_stop_ratio: float = DEFAULT_EARLY_STOP_RATIO
    early_stop_min_speedup: float = DEFAULT_EARLY_STOP_MIN_SPEEDUP
    early_stopped: bool = False
    early_stop_config: str = ""
    early_stop_reason: str = ""
    skipped_candidates: List[str] = field(default_factory=list)
    early_stop_audit: Dict[str, object] = field(default_factory=dict)
    mismatch_diagnoses: List[MismatchDiagnosis] = field(default_factory=list)
    warnings: List[str] = field(default_factory=list)

    def to_dict(self) -> Dict[str, object]:
        return {
            "executed": self.executed,
            "verified": self.verified,
            "failure_reason": self.failure_reason,
            "skipped_reason": self.skipped_reason,
            "measurement_scope": self.measurement_scope,
            "measured_objects": self.measured_objects,
            "candidates": [c.to_dict() for c in self.candidates],
            "entries": [e.to_dict() for e in self.entries],
            "winner_label": self.winner_label,
            "winner_ge_mode": self.winner_ge_mode,
            "winner_requires_profiling_env": self.winner_requires_profiling_env,
            "winner_speedup": round(self.winner_speedup, 4),
            "rolled_back_to_default": self.rolled_back_to_default,
            "early_stop_enabled": self.early_stop_enabled,
            "early_stop_ratio": round(self.early_stop_ratio, 4),
            "early_stop_min_speedup": round(self.early_stop_min_speedup, 4),
            "early_stopped": self.early_stopped,
            "early_stop_config": self.early_stop_config,
            "early_stop_reason": self.early_stop_reason,
            "skipped_candidates": self.skipped_candidates,
            "early_stop_audit": self.early_stop_audit,
            "mismatch_diagnoses": [m.to_dict() for m in self.mismatch_diagnoses],
            "warnings": self.warnings,
        }


def build_verification_candidates(
    global_rec: GlobalRecommendation,
    *,
    verify_top_k: int = 2,
    extra_configs: Sequence[CandidateConfig] = (),
) -> List[VerificationCandidate]:
    """Merge ``[default] + Top-K recommended + user extra_configs`` preserving order."""
    result: List[VerificationCandidate] = [
        VerificationCandidate(
            CandidateConfig(
                "default", "default", "default", 1, False, source="baseline"
            ),
            origin="baseline",
            must_verify=True,
        )
    ]
    index_by_label: Dict[str, int] = {"default": 0}
    min_sp_gate = float(getattr(global_rec, "min_speedup", POSITIVE_SPEEDUP))

    # Pull Top-K diverse non-default qualifying recommendations from global ranking
    rank_idx = 0
    candidate_order: List[str] = []
    explicit_pruned_default = global_rec.recommended_config == "default" and list(
        global_rec.top_candidates
    ) == ["default"]
    if not explicit_pruned_default:
        if global_rec.top_candidates:
            for cand_lbl in global_rec.top_candidates:
                if cand_lbl and cand_lbl != "default":
                    candidate_order.append(cand_lbl)
        speedup_by_label = {
            str(row["config"]): float(row.get("weighted_predicted_speedup", 1.0))
            for row in global_rec.ranked_configs
        }
        # Only backfill from ranked_configs for legacy reports lacking top_candidates
        if not candidate_order:
            for row in global_rec.ranked_configs:
                lbl = str(row["config"])
                if lbl != "default" and lbl not in candidate_order:
                    candidate_order.append(lbl)

        for label in candidate_order:
            if label == "default" or label in index_by_label:
                continue
            if speedup_by_label and speedup_by_label.get(label, 1.0) < min_sp_gate:
                continue
            rank_idx += 1
            if rank_idx > verify_top_k:
                break
            cfg = parse_candidate_config(label, source="auto")
            index_by_label[label] = len(result)
            result.append(VerificationCandidate(cfg, origin=f"recommended#{rank_idx}"))

    # Always append user-specified extra configs; preserve mandatory flag on overlap.
    for extra in extra_configs:
        if extra.label in index_by_label:
            idx = index_by_label[extra.label]
            existing = result[idx]
            result[idx] = VerificationCandidate(
                existing.config, origin=existing.origin, must_verify=True
            )
            continue
        index_by_label[extra.label] = len(result)
        result.append(
            VerificationCandidate(extra, origin="user_extra", must_verify=True)
        )

    return result


def _find_latest_summary_json(batch_dir: Path) -> Optional[Path]:
    found = sorted(
        batch_dir.glob("run_*/summary.json"),
        key=lambda p: p.stat().st_mtime,
        reverse=True,
    )
    return found[0] if found else None


def _aggregate_multigraph_steps(
    run_dir: Path,
    by_mode: Dict[str, Dict[str, object]],
    *,
    drop_first: int,
    min_steps: int,
    trials: Sequence[dict] = (),
) -> Tuple[Dict[str, Dict[str, object]], str, List[str]]:
    """Aggregate end-to-end STEP sums across all execution objects when multiple exist."""
    trial_dirs = sorted(run_dir.glob("trial_*"))
    if not trial_dirs:
        return by_mode, "single_graph", []

    # Map mode -> list of per-trial {exec_key: {step: cost_us}}
    per_mode_trials: Dict[str, List[Dict[str, Dict[int, float]]]] = defaultdict(list)
    all_keys: set[str] = set()

    for tdir in trial_dirs:
        # The driver writes steps.csv even when it rejects a trial.
        index = tdir.name.split("_")[1]
        if index.isdecimal() and int(index) < len(trials):
            trial = trials[int(index)]
            if isinstance(trial, dict) and (
                trial.get("valid") is False or trial.get("exit_code", 0) != 0
            ):
                continue
        steps_csv = tdir / "steps.csv"
        if not steps_csv.is_file():
            continue
        try:
            with steps_csv.open("r", encoding="utf-8", newline="") as fh:
                rows = list(csv.DictReader(fh))
        except OSError:
            continue
        if not rows:
            continue
        # Group valid retained steps by (mode, key)
        mode_seen: Optional[str] = None
        key_costs: Dict[str, Dict[int, float]] = defaultdict(dict)
        bad_trial = False
        for row in rows:
            try:
                step_num = int(row.get("step", "0"))
                ret_v = int(row.get("ret", "0"))
                sret_v = int(row.get("sync_ret", "0"))
                cost_v = float(row.get("cost_us", "0"))
            except ValueError:
                bad_trial = True
                break
            if step_num < drop_first:
                continue
            if ret_v != 0 or sret_v != 0 or cost_v < 0:
                bad_trial = True
                break
            m_val = (row.get("mode") or "").strip()
            k_val = (row.get("execution") or row.get("key") or "").strip()
            if not m_val or not k_val:
                continue
            if mode_seen is None:
                mode_seen = m_val
            elif mode_seen != m_val:
                bad_trial = True
                break
            key_costs[k_val][step_num] = cost_v
            all_keys.add(k_val)
        if not bad_trial and mode_seen and key_costs:
            per_mode_trials[mode_seen].append(dict(key_costs))

    if len(all_keys) <= 1 or not per_mode_trials:
        return by_mode, "single_graph", sorted(all_keys)

    # A short candidate must not shrink the baseline graph set for the whole batch.
    default_trials = per_mode_trials.get("default", [])
    if not default_trials:
        return by_mode, "single_graph", sorted(all_keys)
    common_keys = set(default_trials[0].keys())
    for td in default_trials[1:]:
        common_keys &= set(td.keys())
    ordered_keys = sorted(common_keys)
    if len(ordered_keys) <= 1:
        return by_mode, "single_graph", ordered_keys

    # Recompute end-to-end total cost across all common execution objects per step
    updated = {k: dict(v) for k, v in by_mode.items()}
    for mode, row in updated.items():
        tlist = per_mode_trials.get(mode, [])
        e2e_samples: List[float] = []
        valid_trials = 0
        for td in tlist:
            # A missing STEP must not shift the remaining costs onto different steps.
            common_steps = set.intersection(*(set(td.get(k, {})) for k in ordered_keys))
            if len(common_steps) < min_steps:
                continue
            valid_trials += 1
            for step in common_steps:
                e2e_samples.append(sum(td[k][step] for k in ordered_keys))
        if not e2e_samples:
            # Never compare a primary-graph fallback against an end-to-end baseline.
            row.update(
                valid_trials=0,
                steps=0,
                mean_us=None,
                median_us=None,
                p90_us=None,
                cv=None,
                speedup=None,
            )
            reason = "Insufficient multi-graph STEP samples."
            row["reasons"] = f"{row.get('reasons') or ''} {reason}".strip()
        else:
            ordered_s = sorted(e2e_samples)
            mean_v = statistics.mean(ordered_s)
            med_v = statistics.median(ordered_s)
            p90_v = ordered_s[max(0, math.ceil(0.9 * len(ordered_s)) - 1)]
            std_v = statistics.pstdev(ordered_s) if len(ordered_s) > 1 else 0.0
            cv_v = (std_v / mean_v) if mean_v > 0 else 0.0
            row["valid_trials"] = valid_trials
            row["steps"] = len(ordered_s)
            row["mean_us"] = round(mean_v, 2)
            row["median_us"] = round(med_v, 2)
            row["p90_us"] = round(p90_v, 2)
            row["cv"] = round(cv_v, 4)
    return updated, "multi_graph_e2e", ordered_keys


def _run_autotune_batch(
    autotune_script: Path,
    run_command: str,
    ge_modes: Sequence[str],
    batch_dir: Path,
    *,
    repeat: int,
    drop_first: int,
    min_steps: int,
    timeout: int,
    extra_env: Optional[Dict[str, str]] = None,
) -> Tuple[Dict[str, Dict[str, object]], Dict[str, object]]:
    """Invoke ``ge_ms_autotune.py`` in an isolated invocation dir and parse results."""
    inv_dir = batch_dir / f"inv_{uuid.uuid4().hex[:10]}"
    inv_dir.mkdir(parents=True, exist_ok=True)
    argv = [
        sys.executable,
        str(autotune_script),
        "--mode",
        "online",
        "--run-command",
        run_command,
        "--configs",
        ",".join(ge_modes),
        "--repeat",
        str(repeat),
        "--drop-first",
        str(drop_first),
        "--min-steps",
        str(min_steps),
        "--timeout",
        str(timeout),
        "--output-dir",
        str(inv_dir),
    ]
    env = os.environ.copy()
    # Ensure clean timing without dump/profiling interference
    for key in (
        "DUMP_GE_GRAPH",
        "DUMP_GRAPH_FORMAT",
        "DUMP_GRAPH_LEVEL",
        "DUMP_GRAPH_PATH",
    ):
        env.pop(key, None)
    if extra_env:
        env.update(extra_env)

    # Account for ge_ms_autotune.py implicitly prepending 'default' baseline to every batch.
    eff_cfg_count = len(set(ge_modes) | {"default"})
    batch_timeout = (
        None
        if timeout <= 0
        else max(timeout * eff_cfg_count * max(1, repeat) + 30, timeout + 30)
    )

    log_path = inv_dir / "autotune_driver.log"
    meta: Dict[str, object] = {
        "inv_dir": str(inv_dir),
        "returncode": None,
        "error": "",
        "measurement_scope": "single_graph",
        "measured_objects": [],
    }
    try:
        with log_path.open("w", encoding="utf-8") as handle:
            proc = subprocess.run(
                argv,
                env=env,
                stdout=handle,
                stderr=subprocess.STDOUT,
                timeout=batch_timeout,
                check=False,
            )
        meta["returncode"] = proc.returncode
        if proc.returncode != 0:
            meta["error"] = (
                f"autotune driver exited with code {proc.returncode} (see {log_path})"
            )
    except subprocess.TimeoutExpired:
        meta["returncode"] = 124
        meta["error"] = f"autotune batch timed out after {batch_timeout}s"
        return {}, meta
    except OSError as exc:
        meta["returncode"] = 127
        meta["error"] = f"failed to launch autotune driver: {exc}"
        return {}, meta

    summary_path = _find_latest_summary_json(inv_dir)
    if summary_path is None:
        if not meta["error"]:
            meta["error"] = f"no summary.json produced under {inv_dir}"
        return {}, meta
    if meta["returncode"] != 0:
        # Driver failed before completing cleanly; do not trust partial/stale outputs.
        return {}, meta

    payload = json.loads(summary_path.read_text(encoding="utf-8"))
    by_mode: Dict[str, Dict[str, object]] = {}
    rows = payload.get("summaries") or payload.get("results") or []
    for row in rows:
        by_mode[str(row["config"])] = row

    by_mode, scope, measured_objs = _aggregate_multigraph_steps(
        summary_path.parent,
        by_mode,
        drop_first=drop_first,
        min_steps=min_steps,
        trials=payload.get("trials") or [],
    )
    meta["measurement_scope"] = scope
    meta["measured_objects"] = measured_objs
    return by_mode, meta


def _verdict(median_us: Optional[float], speedup: Optional[float]) -> str:
    if median_us is None:
        return "invalid data"
    if speedup is None:
        return "no baseline"
    if speedup >= POSITIVE_SPEEDUP:
        return "improvement"
    if speedup >= NEUTRAL_SPEEDUP:
        return "neutral"
    return "regression"


def _compute_realized_gain_ratio(
    actual_speedup: Optional[float],
    predicted_speedup: Optional[float],
    ref_top1_pred: float,
) -> Optional[float]:
    """Compute ``(actual - 1) / (max(pred, top1_pred) - 1)`` net gain realization."""
    if actual_speedup is None:
        return None
    ref_pred = max(predicted_speedup or 1.0, ref_top1_pred)
    pred_gain = ref_pred - 1.0
    if pred_gain < 0.01:
        return None
    return (actual_speedup - 1.0) / pred_gain


def _check_early_stop(
    actual_speedup: Optional[float],
    predicted_speedup: Optional[float],
    ref_top1_pred: float,
    *,
    early_stop_ratio: float,
    early_stop_min_speedup: float,
) -> Tuple[bool, Optional[float]]:
    """Return ``(should_stop, realized_gain_ratio)`` under satisficing early-stop."""
    realized = _compute_realized_gain_ratio(
        actual_speedup, predicted_speedup, ref_top1_pred
    )
    if actual_speedup is None or realized is None:
        return False, realized
    return (
        actual_speedup >= early_stop_min_speedup and realized >= early_stop_ratio
    ), realized


def _build_early_stop_audit(
    *,
    early_stop_enabled: bool,
    early_stop_ratio: float,
    early_stop_min_speedup: float,
    early_stopped: bool,
    early_stop_config: str,
    skipped_candidates: Sequence[str],
    entries: Sequence[VerificationEntry],
    base_median_us: Optional[float],
    winner_label: str,
    winner_speedup: float,
    rolled_back: bool,
) -> Dict[str, object]:
    """Evaluate whether ``early_stop_ratio`` was appropriate and suggest tuning."""
    tested_auto = [
        e
        for e in entries
        if e.label != "default"
        and e.origin.startswith("recommended#")
        and e.median_us is not None
    ]
    realized_vals: List[float] = []
    for entry in tested_auto:
        if entry.realized_gain_ratio is not None:
            realized_vals.append(entry.realized_gain_ratio)
    best_realized = max(realized_vals) if realized_vals else None

    if not early_stop_enabled:
        return {
            "status": "disabled",
            "configured_ratio": round(early_stop_ratio, 4),
            "recommended_ratio": round(early_stop_ratio, 4),
            "observed_best_realized_ratio": round(best_realized, 4)
            if best_realized is not None
            else None,
            "suggestion": "已通过 --no-early-stop 关闭早停，全量验证了所有候选配置。",
        }

    if rolled_back:
        return {
            "status": "no_gain_rollback",
            "configured_ratio": round(early_stop_ratio, 4),
            "recommended_ratio": round(early_stop_ratio, 4),
            "observed_best_realized_ratio": round(best_realized, 4)
            if best_realized is not None
            else None,
            "suggestion": "实测未达正收益阈值并已自动回退 default，无需调整早停阈值。",
        }

    if early_stopped:
        if base_median_us is not None and base_median_us < 60.0:
            saved_us = base_median_us * (1.0 - 1.0 / max(winner_speedup, 1.0))
            if saved_us < 5.0:
                return {
                    "status": "caution_tiny_graph_jitter",
                    "configured_ratio": round(early_stop_ratio, 4),
                    "recommended_ratio": min(0.95, round(early_stop_ratio + 0.10, 2)),
                    "observed_best_realized_ratio": round(best_realized, 4)
                    if best_realized is not None
                    else None,
                    "suggestion": (
                        f"极小图（基线 {base_median_us:.1f}us）在 {early_stop_config} 触发早停，但绝对节省仅 "
                        f"{saved_us:.1f}us（<5us），易受计时抖动影响；建议用 --no-early-stop 或开启 --diagnose-mismatch 确认是否真拆流。"
                    ),
                }
        return {
            "status": "optimal_early_stop",
            "configured_ratio": round(early_stop_ratio, 4),
            "recommended_ratio": round(early_stop_ratio, 4),
            "observed_best_realized_ratio": round(best_realized, 4)
            if best_realized is not None
            else None,
            "suggestion": (
                f"当前早停阈值 {early_stop_ratio:.0%} 合理：{early_stop_config} 已兑现 "
                f"{(best_realized or 0.0):.0%} 预估增益（实测 {winner_speedup:.2f}x），"
                f"省去 {len(skipped_candidates)} 个冗余候选测试。"
                + (
                    f" 若需追求极限上限，可用 --no-early-stop 补测 {list(skipped_candidates)}。"
                    if skipped_candidates
                    else ""
                )
            ),
        }

    # Not early-stopped even though we found a positive speedup winner
    if (
        len(tested_auto) >= 2
        and winner_speedup >= early_stop_min_speedup
        and best_realized is not None
        and 0.50 <= best_realized < early_stop_ratio
    ):
        suggested = max(0.55, round(best_realized - 0.05, 2))
        return {
            "status": "too_strict_missed_early_stop",
            "configured_ratio": round(early_stop_ratio, 4),
            "recommended_ratio": suggested,
            "observed_best_realized_ratio": round(best_realized, 4),
            "suggestion": (
                f"实测最佳 {winner_label} 已获 {winner_speedup:.2f}x 明显加速，但因仿真偏乐观、"
                f"净增益兑现率仅 {best_realized:.0%}（低于阈值 {early_stop_ratio:.0%}）导致跑满全部 {len(tested_auto)} 个推荐候选；"
                f"同类模型/芯片下可将 --early-stop-ratio 放宽至 {suggested:.2f} 以减少寻优次数。"
            ),
        }

    return {
        "status": "exhausted_within_expectation",
        "configured_ratio": round(early_stop_ratio, 4),
        "recommended_ratio": round(early_stop_ratio, 4),
        "observed_best_realized_ratio": round(best_realized, 4)
        if best_realized is not None
        else None,
        "suggestion": (
            f"本次已完成全部 {len(tested_auto)} 个推荐候选验证（最佳 {winner_label} = {winner_speedup:.2f}x），"
            f"当前阈值 {early_stop_ratio:.0%} 设置合理。"
        ),
    }


def run_board_verification(
    run_command: str,
    global_rec: GlobalRecommendation,
    verify_dir: Path,
    *,
    verify_top_k: int = 3,
    extra_configs: Sequence[CandidateConfig] = (),
    profiling_csv_for_weighted: Optional[Path] = None,
    baseline_profiling: Optional[ProfilingDataset] = None,
    baseline_proto_path: Optional[Path] = None,
    autotune_script: Path = DEFAULT_AUTOTUNE_SCRIPT,
    repeat: int = 3,
    drop_first: int = 1,
    min_steps: int = 5,
    timeout: int = 1800,
    diagnose_mismatch: bool = False,
    early_stop: bool = True,
    early_stop_ratio: float = DEFAULT_EARLY_STOP_RATIO,
    early_stop_min_speedup: float = DEFAULT_EARLY_STOP_MIN_SPEEDUP,
) -> VerificationReport:
    """Execute lightweight on-board verification for ``default`` + Top-K + ``extra_configs``.

    When ``early_stop=True`` (default), auto-recommended candidates are verified sequentially
    and stop immediately once a candidate achieves both obvious speedup and at least
    ``early_stop_ratio`` of the predicted net gain. User-specified ``--extra-configs`` are
    always respected.
    """
    candidates = build_verification_candidates(
        global_rec, verify_top_k=verify_top_k, extra_configs=extra_configs
    )
    if len(candidates) <= 1:
        return VerificationReport(
            executed=False,
            verified=False,
            skipped_reason="All static graphs recommended 'default' and no --extra-configs were provided.",
            candidates=candidates,
            early_stop_enabled=early_stop,
            early_stop_ratio=early_stop_ratio,
            early_stop_min_speedup=early_stop_min_speedup,
        )

    if not autotune_script.is_file():
        return VerificationReport(
            executed=False,
            verified=False,
            failure_reason=f"ge_ms_autotune.py not found at {autotune_script}.",
            skipped_reason=f"ge_ms_autotune.py not found at {autotune_script}.",
            candidates=candidates,
            early_stop_enabled=early_stop,
            early_stop_ratio=early_stop_ratio,
            early_stop_min_speedup=early_stop_min_speedup,
            warnings=[f"Missing autotune script: {autotune_script}"],
        )

    verify_dir.mkdir(parents=True, exist_ok=True)
    predicted_map = {
        str(row["config"]): float(row["weighted_predicted_speedup"])
        for row in global_rec.ranked_configs
    }
    predicted_map.setdefault("default", 1.0)
    ref_top1_pred = max(
        [
            predicted_map.get(c.config.label, 1.0)
            for c in candidates
            if c.origin.startswith("recommended#")
        ]
        or [global_rec.weighted_predicted_speedup, 1.0]
    )

    warnings: List[str] = []
    raw_results: Dict[str, Dict[str, object]] = {}
    batch_base_medians: Dict[str, Optional[float]] = {}
    measurement_scope = "single_graph"
    measured_objects: List[str] = []
    has_prof_csv = (
        profiling_csv_for_weighted is not None and profiling_csv_for_weighted.is_file()
    )

    def _extract_valid_median(row: Optional[Dict[str, object]]) -> Optional[float]:
        if not row:
            return None
        med = row.get("median_us")
        valid_t = int(row.get("valid_trials", 1))
        if valid_t <= 0:
            return None
        return float(med) if isinstance(med, (int, float)) and med > 0 else None

    def _run_group(
        group_cands: Sequence[VerificationCandidate],
        batch_name: str,
        *,
        include_default: bool,
        use_prof: bool,
    ) -> None:
        nonlocal measurement_scope, measured_objects
        if not group_cands:
            return
        if use_prof and not has_prof_csv:
            warnings.append(
                f"Skipped weighted (+prof) candidates {[c.config.label for c in group_cands]} "
                "during verification because steady-state profiling CSV is unavailable."
            )
            return
        modes: List[str] = []
        if include_default:
            modes.append("default")
        for c in group_cands:
            if c.config.ge_mode not in modes:
                modes.append(c.config.ge_mode)
        extra_env = (
            {"MINIDAG_PROFILING_PATH": str(profiling_csv_for_weighted)}
            if use_prof
            else {"MINIDAG_PROFILING_PATH": ""}
        )
        batch_out, batch_meta = _run_autotune_batch(
            autotune_script,
            run_command,
            modes,
            verify_dir / batch_name,
            repeat=repeat,
            drop_first=drop_first,
            min_steps=min_steps,
            timeout=timeout,
            extra_env=extra_env,
        )
        if batch_meta.get("error"):
            warnings.append(str(batch_meta["error"]))
        if batch_meta.get("measurement_scope") == "multi_graph_e2e":
            measurement_scope = "multi_graph_e2e"
            measured_objects = list(batch_meta.get("measured_objects", []))
        elif not measured_objects and batch_meta.get("measured_objects"):
            measured_objects = list(batch_meta.get("measured_objects", []))

        batch_def_row = batch_out.get("default")
        batch_def_med = _extract_valid_median(batch_def_row)
        if batch_def_row is not None and (
            "default" not in raw_results
            or _extract_valid_median(raw_results.get("default")) is None
        ):
            raw_results["default"] = batch_def_row
            batch_base_medians["default"] = batch_def_med

        for c in group_cands:
            if c.config.ge_mode in batch_out:
                raw_results[c.config.label] = batch_out[c.config.ge_mode]
                # Normalize every candidate strictly against its OWN batch's default baseline.
                batch_base_medians[c.config.label] = batch_def_med

    def _get_base_median(label: Optional[str] = None) -> Optional[float]:
        if label and label in batch_base_medians:
            return batch_base_medians[label]
        return _extract_valid_median(raw_results.get("default"))

    min_win_sp = float(getattr(global_rec, "min_speedup", POSITIVE_SPEEDUP))
    auto_cands = [c for c in candidates if c.origin.startswith("recommended#")]
    extra_cands = [c for c in candidates if c.origin == "user_extra"]
    executed_cands: List[VerificationCandidate] = [candidates[0]]  # baseline default
    early_stopped = False
    early_stop_config = ""
    early_stop_reason = ""
    skipped_candidates: List[str] = []
    deferred_mandatory: List[VerificationCandidate] = []

    if early_stop and len(auto_cands) >= 2:
        # Sequential satisficing verification over auto-recommended Top-K
        for idx, cand in enumerate(auto_cands):
            _run_group(
                [cand],
                f"autotune_step_{idx + 1}",
                include_default=True,
                use_prof=cand.config.use_profiling,
            )
            executed_cands.append(cand)
            base_med = _get_base_median(cand.config.label)
            row = raw_results.get(cand.config.label)
            med_f = _extract_valid_median(row)
            sp = (base_med / med_f) if (base_med and med_f) else None
            should_stop, realized = _check_early_stop(
                sp,
                predicted_map.get(cand.config.label),
                ref_top1_pred,
                early_stop_ratio=early_stop_ratio,
                # Never skip the next candidate for a result that would roll back.
                early_stop_min_speedup=max(early_stop_min_speedup, min_win_sp),
            )
            if should_stop and idx + 1 < len(auto_cands):
                next_idx = idx + 1
                remaining = auto_cands[next_idx:]
                skippable = [c for c in remaining if not c.must_verify]
                deferred_mandatory = [c for c in remaining if c.must_verify]
                if skippable:
                    early_stopped = True
                    early_stop_config = cand.config.label
                    skipped_candidates = [c.config.label for c in skippable]
                    early_stop_reason = (
                        f"{cand.config.label} achieved {sp:.2f}x on board "
                        f"(realized {(realized or 0.0):.0%} >= {early_stop_ratio:.0%} of predicted gain); "
                        f"skipped remaining {len(skipped_candidates)} non-mandatory auto candidate(s)."
                    )
                    break

        # Always honor mandatory candidates (explicit --extra-configs including overlaps).
        mandatory_queue = deferred_mandatory + extra_cands
        if mandatory_queue:
            unw_ext = [c for c in mandatory_queue if not c.config.use_profiling]
            w_ext = [c for c in mandatory_queue if c.config.use_profiling]
            if unw_ext:
                _run_group(
                    unw_ext,
                    "autotune_extra_unweighted",
                    include_default=True,
                    use_prof=False,
                )
            if w_ext:
                _run_group(
                    w_ext,
                    "autotune_extra_weighted",
                    include_default=True,
                    use_prof=True,
                )
            executed_cands.extend(mandatory_queue)
    else:
        # Batch verification (single auto candidate, only extra configs, or --no-early-stop)
        non_def = [c for c in candidates if c.config.label != "default"]
        unw = [c for c in non_def if not c.config.use_profiling]
        w = [c for c in non_def if c.config.use_profiling]
        if unw:
            _run_group(
                unw,
                "autotune_unweighted",
                include_default=True,
                use_prof=False,
            )
        if w:
            _run_group(
                w,
                "autotune_weighted",
                include_default=True,
                use_prof=True,
            )
        executed_cands = list(candidates)

    base_median_f = _get_base_median()

    entries: List[VerificationEntry] = []
    for cand in executed_cands:
        row = raw_results.get(cand.config.label)
        pred_sp = predicted_map.get(cand.config.label)
        if row is None:
            entries.append(
                VerificationEntry(
                    label=cand.config.label,
                    ge_mode=cand.config.ge_mode,
                    use_profiling=cand.config.use_profiling,
                    origin=cand.origin,
                    valid_runs=0,
                    total_runs=repeat,
                    steps=0,
                    mean_us=None,
                    median_us=None,
                    p90_us=None,
                    cv=None,
                    actual_speedup=None,
                    predicted_speedup=pred_sp,
                    verdict="invalid data",
                    reasons="No autotune summary record produced.",
                )
            )
            continue

        med_f = _extract_valid_median(row)
        cand_base_med = _get_base_median(cand.config.label)
        sp = (
            1.0
            if cand.config.label == "default" and med_f is not None
            else ((cand_base_med / med_f) if (cand_base_med and med_f) else None)
        )
        realized = (
            _compute_realized_gain_ratio(sp, pred_sp, ref_top1_pred)
            if cand.config.label != "default"
            else None
        )
        entries.append(
            VerificationEntry(
                label=cand.config.label,
                ge_mode=cand.config.ge_mode,
                use_profiling=cand.config.use_profiling,
                origin=cand.origin,
                valid_runs=int(row.get("valid_trials", 0)),
                total_runs=int(row.get("trials", repeat)),
                steps=int(row.get("steps", 0)),
                mean_us=row.get("mean_us"),  # type: ignore[arg-type]
                median_us=med_f,
                p90_us=row.get("p90_us"),  # type: ignore[arg-type]
                cv=row.get("cv"),  # type: ignore[arg-type]
                actual_speedup=sp,
                predicted_speedup=pred_sp,
                verdict=_verdict(med_f, sp),
                reasons=str(row.get("reasons", "")),
                realized_gain_ratio=realized,
            )
        )

    entries.sort(
        key=lambda e: (
            e.actual_speedup is None,
            -(e.actual_speedup if e.actual_speedup is not None else 0.0),
            e.median_us if e.median_us is not None else 1e18,
            e.label,
        )
    )

    default_entry = next((e for e in entries if e.label == "default"), None)
    has_valid_baseline = (
        default_entry is not None
        and default_entry.valid_runs > 0
        and default_entry.median_us is not None
    )
    comparable_candidates = [
        e
        for e in entries
        if e.label != "default"
        and e.valid_runs > 0
        and e.median_us is not None
        and e.actual_speedup is not None
    ]
    verified = has_valid_baseline and bool(comparable_candidates)
    failure_reason = ""

    if not verified:
        winner_label = "default"
        winner_mode = "default"
        winner_prof = False
        winner_sp = 1.0
        rolled_back = False
        if not has_valid_baseline:
            failure_reason = "No valid baseline STEP measurements were produced; on-board verification failed."
        else:
            failure_reason = (
                "No candidate produced valid STEP measurements to compare against baseline; "
                "on-board verification failed."
            )
        warnings.append(failure_reason)
    else:
        qualifying = []
        for entry in comparable_candidates:
            if (entry.actual_speedup or 0.0) >= min_win_sp:
                qualifying.append(entry)
        if qualifying:
            win = qualifying[0]
            winner_label = win.label
            winner_mode = win.ge_mode
            winner_prof = win.use_profiling
            winner_sp = win.actual_speedup or 1.0
            rolled_back = False
        else:
            winner_label = "default"
            winner_mode = "default"
            winner_prof = False
            winner_sp = 1.0
            rolled_back = True

    audit = _build_early_stop_audit(
        early_stop_enabled=early_stop,
        early_stop_ratio=early_stop_ratio,
        early_stop_min_speedup=early_stop_min_speedup,
        early_stopped=early_stopped,
        early_stop_config=early_stop_config,
        skipped_candidates=skipped_candidates,
        entries=entries,
        base_median_us=base_median_f,
        winner_label=winner_label,
        winner_speedup=winner_sp,
        rolled_back=rolled_back,
    )

    mismatch_list: List[MismatchDiagnosis] = []
    if diagnose_mismatch and baseline_profiling is not None:
        # Diagnose any recommended candidate that predicted >= 1.05x yet failed on board (< 1.05x)
        targets = [
            e
            for e in entries
            if e.label != "default"
            and (e.predicted_speedup or 1.0) >= POSITIVE_SPEEDUP
            and (e.actual_speedup is not None and e.actual_speedup < POSITIVE_SPEEDUP)
        ]
        base_graph = None
        if baseline_proto_path and baseline_proto_path.is_file():
            parsed_b = parse_ge_proto_file(baseline_proto_path)
            if parsed_b:
                base_graph = parsed_b[0]

        for target in targets[:2]:
            diag_dir = (
                verify_dir
                / f"mismatch_{target.label.replace(':', '_').replace('+', '_')}"
                / f"inv_{uuid.uuid4().hex[:10]}"
            )
            extra_env = {"GE_AUTO_MULTISTREAM_PARALLEL_MODE": target.ge_mode}
            if target.use_profiling and profiling_csv_for_weighted:
                extra_env["MINIDAG_PROFILING_PATH"] = str(profiling_csv_for_weighted)
            collector = LocalCollector(run_command)
            art = collector.collect(diag_dir, extra_env=extra_env, timeout=timeout)
            if art.exit_code != 0:
                warnings.append(
                    f"Skipped mismatch diagnosis for {target.label}: collection exited with code {art.exit_code}."
                )
            elif not art.profiling_csv or not art.profiling_csv.is_file():
                warnings.append(
                    f"Skipped mismatch diagnosis for {target.label}: no profiling CSV collected."
                )
            else:
                cand_prof = parse_profiling_csv(art.profiling_csv)
                cand_graph = None
                if art.dump_dir.is_dir() and base_graph is not None:
                    base_id = normalize_ge_graph_identity(base_graph.name)
                    cand_bundles = discover_graphs_from_dir(art.dump_dir)
                    for cb in cand_bundles:
                        cand_id = normalize_ge_graph_identity(cb.primary_graph.name)
                        if base_id and cand_id == base_id:
                            matched_stage = cb.stage_graphs.get(base_graph.stage_name)
                            cand_graph = (
                                matched_stage
                                if matched_stage is not None
                                else cb.primary_graph
                            )
                            break
                mismatch_list.append(
                    diagnose_post_verify_mismatch(
                        target.label,
                        baseline_profiling,
                        cand_prof,
                        baseline_graph=base_graph,
                        candidate_graph=cand_graph,
                        actual_speedup_override=target.actual_speedup,
                    )
                )

    report = VerificationReport(
        executed=True,
        verified=verified,
        failure_reason=failure_reason,
        measurement_scope=measurement_scope,
        measured_objects=measured_objects,
        candidates=candidates,
        entries=entries,
        winner_label=winner_label,
        winner_ge_mode=winner_mode,
        winner_requires_profiling_env=winner_prof,
        winner_speedup=winner_sp,
        rolled_back_to_default=rolled_back,
        early_stop_enabled=early_stop,
        early_stop_ratio=early_stop_ratio,
        early_stop_min_speedup=early_stop_min_speedup,
        early_stopped=early_stopped,
        early_stop_config=early_stop_config,
        early_stop_reason=early_stop_reason,
        skipped_candidates=skipped_candidates,
        early_stop_audit=audit,
        mismatch_diagnoses=mismatch_list,
        warnings=warnings,
    )
    (verify_dir / "verification_result.json").write_text(
        json.dumps(report.to_dict(), indent=2, ensure_ascii=False),
        encoding="utf-8",
    )
    return report
